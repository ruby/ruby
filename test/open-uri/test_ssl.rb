# frozen_string_literal: true
require 'test/unit'
require 'open-uri'
require 'tmpdir'
require_relative 'utils'
begin
  require 'openssl'
rescue LoadError
end

class TestOpenURISSL < Test::Unit::TestCase
  include TestOpenURIUtils

  def setup
    @proxies = %w[http_proxy HTTP_PROXY https_proxy HTTPS_PROXY ftp_proxy FTP_PROXY no_proxy]
    @old_proxies = @proxies.map {|k| ENV[k] }
    @proxies.each {|k| ENV[k] = nil }
  end

  def teardown
    @proxies.each_with_index {|k, i| ENV[k] = @old_proxies[i] }
  end

  def setup_validation(srv, dr)
    cacert_filename = "#{dr}/cacert.pem"
    URI.open(cacert_filename, "w") {|f| f << CA_CERT }
    if srv.respond_to?(:mount_proc)
      srv.mount_proc("/data", lambda { |req, res| res.body = "ddd" } )
    end
    cacert_filename
  end

  def test_validation_success
    with_https {|srv, dr, url|
      cacert_filename = setup_validation(srv, dr)
      URI.open("#{url}/data", :ssl_ca_cert => cacert_filename) {|f|
        assert_equal("200", f.status[0])
        assert_equal("ddd", f.read)
      }
    }
  end

  def test_validation_noverify
    with_https {|srv, dr, url|
      setup_validation(srv, dr)
      URI.open("#{url}/data", :ssl_verify_mode => OpenSSL::SSL::VERIFY_NONE) {|f|
        assert_equal("200", f.status[0])
        assert_equal("ddd", f.read)
      }
    }
  end

  def test_validation_failure
    with_https(nil) {|srv, dr, url|
      setup_validation(srv, dr)
      assert_raise(OpenSSL::SSL::SSLError) { URI.open("#{url}/data") {} }
      sleep 0.5 unless RUBY_PLATFORM =~ /mswin|mingw/
    }
  end

  def test_ssl_min_version
    with_https {|srv, dr, url|
      setup_validation(srv, dr)
      URI.open("#{url}/data", :ssl_verify_mode => OpenSSL::SSL::VERIFY_NONE, :ssl_min_version => :TLS1_2) {|f|
        assert_equal("200", f.status[0])
        assert_equal("ddd", f.read)
      }
    }
  end

  def test_bad_ssl_version
    with_https(nil) {|srv, dr, url|
      setup_validation(srv, dr)
      assert_raise(ArgumentError) {
        URI.open("#{url}/data", :ssl_verify_mode => OpenSSL::SSL::VERIFY_NONE, :ssl_min_version => :TLS_no_such_version) {}
      }
    }
  end

  def test_proxy_cacert_file
    url = nil
    proxy_log_tester = lambda {|proxy_log, proxy_access_log|
      assert_equal(1, proxy_access_log.length)
      assert_match(%r[CONNECT #{url.sub(%r{\Ahttps://}, '')} ], proxy_access_log[0])
      assert_equal([], proxy_log)
    }
    with_https_proxy(proxy_log_tester) {|srv, dr, url_, cacert_filename, cacert_directory, proxy_host, proxy_port|
      url = url_
      URI.open("#{url}/proxy", :proxy=>"http://#{proxy_host}:#{proxy_port}/", :ssl_ca_cert => cacert_filename) {|f|
        assert_equal("200", f.status[0])
        assert_equal("proxy", f.read)
      }
    }
  end

  def test_proxy_cacert_dir
    url = nil
    proxy_log_tester = lambda {|proxy_log, proxy_access_log|
      assert_equal(1, proxy_access_log.length)
      assert_match(%r[CONNECT #{url.sub(%r{\Ahttps://}, '')} ], proxy_access_log[0])
      assert_equal([], proxy_log)
    }
    with_https_proxy(proxy_log_tester) {|srv, dr, url_, cacert_filename, cacert_directory, proxy_host, proxy_port|
      url = url_
      URI.open("#{url}/proxy", :proxy=>"http://#{proxy_host}:#{proxy_port}/", :ssl_ca_cert => cacert_directory) {|f|
        assert_equal("200", f.status[0])
        assert_equal("proxy", f.read)
      }
    }
  end

  PQC_HOST = '127.0.0.1'
  PQC_GROUP = 'X25519MLKEM768'

  def test_pqc
    creds = self.class.pqc_credentials
    omit "ML-KEM and ML-DSA are not negotiable in this environment" unless creds
    ctx = self.class.pqc_server_context(creds)
    TCPServer.open(PQC_HOST, 0) do |tcp|
      server = Thread.new do
        sock = tcp.accept
        ssl = OpenSSL::SSL::SSLSocket.new(sock, ctx)
        ssl.accept
        ssl.gets("\r\n\r\n")
        ssl.write "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 3\r\nConnection: close\r\n\r\nddd"
        [ssl.group, ssl.sigalg]
      ensure
        sock&.close
      end
      server.report_on_exception = false
      Dir.mktmpdir do |dir|
        cacert_filename = "#{dir}/cacert.pem"
        File.write(cacert_filename, creds[:ca_cert].to_pem)
        URI.open("https://#{PQC_HOST}:#{tcp.addr[1]}/data", :ssl_ca_cert => cacert_filename) {|f|
          assert_equal("200", f.status[0])
          assert_equal("ddd", f.read)
        }
        assert_equal([PQC_GROUP, "mldsa65"], server.value)
      ensure
        server.kill
      end
    end
  end

  # ML-KEM and ML-DSA need OpenSSL 3.5 and the openssl gem 4.0, and a system
  # crypto policy can still keep them out of the default configuration, so
  # probe the same handshake on a loopback before relying on them.
  def self.pqc_credentials
    return @pqc_credentials if defined?(@pqc_credentials)
    @pqc_credentials = begin
      creds = issue_pqc_credentials
      creds if pqc_handshake?(creds)
    rescue OpenSSL::OpenSSLError, NoMethodError, TypeError, SystemCallError
      nil
    end
  end

  def self.issue_pqc_credentials
    ca_key = OpenSSL::PKey.generate_key("ML-DSA-65")
    ca_cert = issue_pqc_cert(1, "/CN=Ruby PQC Test CA", ca_key, nil, ca_key)
    server_key = OpenSSL::PKey.generate_key("ML-DSA-65")
    server_cert = issue_pqc_cert(2, "/CN=#{PQC_HOST}", server_key, ca_cert, ca_key)
    {ca_cert: ca_cert, server_cert: server_cert, server_key: server_key}
  end

  def self.issue_pqc_cert(serial, subject, key, issuer_cert, issuer_key)
    cert = OpenSSL::X509::Certificate.new
    cert.version = 2
    cert.serial = serial
    cert.subject = OpenSSL::X509::Name.parse(subject)
    cert.issuer = issuer_cert ? issuer_cert.subject : cert.subject
    cert.public_key = key
    cert.not_before = Time.now - 60
    cert.not_after = Time.now + 3600
    ef = OpenSSL::X509::ExtensionFactory.new(issuer_cert || cert, cert)
    if issuer_cert
      cert.add_extension(ef.create_extension("subjectAltName", "IP:#{PQC_HOST}"))
    else
      cert.add_extension(ef.create_extension("basicConstraints", "CA:TRUE", true))
      cert.add_extension(ef.create_extension("keyUsage", "keyCertSign,cRLSign", true))
    end
    cert.sign(issuer_key, nil)
    cert
  end

  def self.pqc_server_context(creds)
    ctx = OpenSSL::SSL::SSLContext.new
    ctx.cert = creds[:server_cert]
    ctx.key = creds[:server_key]
    ctx.groups = PQC_GROUP
    ctx
  end

  def self.pqc_handshake?(creds)
    sctx = pqc_server_context(creds)
    cctx = OpenSSL::SSL::SSLContext.new
    cctx.cert_store = OpenSSL::X509::Store.new.tap {|s| s.add_cert(creds[:ca_cert]) }
    cctx.verify_mode = OpenSSL::SSL::VERIFY_PEER
    TCPServer.open(PQC_HOST, 0) do |tcp|
      server = Thread.new do
        sock = tcp.accept
        OpenSSL::SSL::SSLSocket.new(sock, sctx).accept
      rescue OpenSSL::OpenSSLError, SystemCallError
      ensure
        sock&.close
      end
      begin
        sock = TCPSocket.new(PQC_HOST, tcp.addr[1])
        OpenSSL::SSL::SSLSocket.new(sock, cctx).connect
        true
      rescue OpenSSL::OpenSSLError, SystemCallError
        false
      ensure
        sock&.close
        server.kill unless server.join(5)
      end
    end
  end

end if defined?(OpenSSL::SSL)
