# frozen_string_literal: true
require_relative "utils"

if defined?(OpenSSL::SSL::DTLSSocket)

class OpenSSL::TestDTLS < OpenSSL::SSLTestCase
  def make_server_context
    sctx = OpenSSL::SSL::SSLContext.dtls
    sctx.add_certificate(@svr_cert, @svr_key)
    sctx
  end

  # Runs the procs and the block in threads and waits for them, in the same
  # way as start_server_proc does.
  private def start_threads(*procs, &block)
    procs << block if block
    threads = procs.map do |pr|
      Thread.new do
        Thread.current.report_on_exception = false
        pr.call
        assert_clean_thread
      end
    end
  ensure
    # If a thread did 'pend', re-raise it.
    pend = nil
    threads&.each { |th|
      begin
        timeout = EnvUtil.apply_timeout_scale(30)
        th.join(timeout) or
          th.raise(RuntimeError, "[start_threads] thread did not exit in #{timeout} secs")
      rescue Test::Unit::PendedError
        pend = $!
      rescue Exception
      end
    }
    raise pend if pend
    assert_join_threads(threads) if threads
  end

  # Yields a pair of UDPSockets that are connected to each other.
  private def socketpair
    host = "127.0.0.1"
    udpc = UDPSocket.new
    udpc.bind(host, 0)
    udps = UDPSocket.new
    udps.bind(host, 0)
    udpc.connect(host, udps.local_address.ip_port)
    udps.connect(host, udpc.local_address.ip_port)

    yield udpc, udps
  ensure
    udpc&.close
    udps&.close
  end

  # Completes the handshake over a pair of underlying sockets, and yields the
  # DTLSSockets of the client and the server.
  private def dtls_pair(csock, ssock, cctx = OpenSSL::SSL::SSLContext.dtls,
                        sctx = make_server_context)
    c = OpenSSL::SSL::DTLSSocket.new(csock, cctx)
    s = OpenSSL::SSL::DTLSSocket.new(ssock, sctx)
    start_threads(proc { s.accept }) { c.connect }
    start_threads { yield c, s }
  end

  def test_handshake
    cctx = OpenSSL::SSL::SSLContext.dtls
    cctx.cert_store = OpenSSL::X509::Store.new.tap { |store|
      store.add_cert(@ca_cert)
    }
    cctx.verify_mode = OpenSSL::SSL::VERIFY_PEER
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock, cctx) do |c, s|
        assert_same(csock, c.to_io)
        assert_match(/\ADTLSv1/, c.ssl_version)
        assert_equal(c.ssl_version, s.ssl_version)
        assert_equal(@svr_cert.to_der, c.peer_cert.to_der)

        assert_equal(3, c.syswrite("abc"))
        assert_equal("abc", s.sysread(100))
        s.syswrite("def")
        assert_equal("def", c.sysread(100))

        c.close
        assert_raise(EOFError) { s.sysread(100) }
      end
    end
  end

  def test_write
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock) do |c, s|
        # Each string is sent as one record
        assert_equal(3, c.syswrite("abc"))
        assert_equal(2, c.write_nonblock("de"))
        assert_equal(3, c.write("fgh"))
        assert_equal(%w[abc de fgh], 3.times.map { s.sysread(100) })

        # A record cannot hold more than 16384 bytes. A string is not split.
        # OpenSSL 4.0 and 4.1 do not raise right after an SSL_read() on c that
        # returned SSL_ERROR_WANT_READ, and #syswrite waits instead:
        # https://github.com/openssl/openssl/issues/34256
        assert_raise_with_message(OpenSSL::SSL::SSLError, /too big/) {
          c.syswrite("x" * 16385)
        }
      end
    end
  end

  def test_read
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock) do |c, s|
        # A read returns data from one record. The rest of the record is kept
        # for the next read.
        c.syswrite("abcdef")
        c.syswrite("gh")
        assert_equal("abcd", s.sysread(4))
        assert_equal(2, s.pending)
        assert_equal("ef", s.sysread(100))
        assert_equal("gh", s.sysread(100))

        c.syswrite("abcdef")
        c.syswrite("gh")
        assert_equal("abcd", s.readpartial(4))
        assert_equal("ef", s.readpartial(100))
        assert_equal("gh", s.readpartial(100))

        c.syswrite("abcdef")
        c.syswrite("gh")
        s.wait_readable
        assert_equal("abcd", s.read_nonblock(4))
        assert_equal("ef", s.read_nonblock(100))
        s.wait_readable
        assert_equal("gh", s.read_nonblock(100))
        assert_equal(:wait_readable, s.read_nonblock(100, exception: false))
      end
    end
  end

  def test_buffering
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock) do |c, s|
        # The other methods of OpenSSL::Buffering treat the records as a
        # stream of bytes
        c.puts("abc", "def")
        c.print("gh", "i\n")
        assert_equal("abc\n", s.gets)
        assert_equal("def\ng", s.read(5))
        assert_equal("hi\n", s.gets)

        c.close
        assert_predicate(s, :eof?)
      end
    end
  end

  private def make_io_like(sock)
    klass = Class.new
    required = %i[
      read_nonblock
      write_nonblock
      wait_readable
      wait_writable
      close
      closed?
    ]
    required.each do |name|
      klass.define_method(name) { |*args, **kwargs|
        sock.__send__(name, *args, **kwargs)
      }
    end
    klass.new
  end

  def test_io_like
    socketpair do |csock, ssock|
      cobj = make_io_like(csock)
      sobj = make_io_like(ssock)
      dtls_pair(cobj, sobj) do |c, s|
        assert_same(cobj, c.to_io)
        c.syswrite("abc")
        assert_equal("abc", s.sysread(100))
        s.syswrite("def")
        assert_equal("def", c.sysread(100))
      end
    end
  end

  def test_context
    ctx = OpenSSL::SSL::SSLContext.dtls
    assert_instance_of(OpenSSL::SSL::SSLContext, ctx)
    assert_equal(OpenSSL::SSL::VERIFY_NONE, ctx.verify_mode)
    assert_raise(ArgumentError) { OpenSSL::SSL::SSLContext.dtls(:DTLS1_2) }

    klass = Class.new(OpenSSL::SSL::SSLContext)
    assert_instance_of(klass, klass.dtls)
  end

  def test_new
    # DTLSSocket.new creates a context for DTLS if none is given
    socketpair do |csock, ssock|
      c = OpenSSL::SSL::DTLSSocket.new(csock)
      s = OpenSSL::SSL::DTLSSocket.new(ssock, make_server_context)
      assert_instance_of(OpenSSL::SSL::SSLContext, c.context)
      start_threads(proc { s.accept }) { c.connect }
      assert_match(/\ADTLSv1/, c.ssl_version)
    end
  end

  def test_servername_cb
    sctx2 = make_server_context
    sctx = make_server_context
    sctx.servername_cb = proc { sctx2 }
    socketpair do |csock, ssock|
      c = OpenSSL::SSL::DTLSSocket.new(csock)
      c.hostname = "localhost"
      s = OpenSSL::SSL::DTLSSocket.new(ssock, sctx)
      start_threads(proc { s.accept }) { c.connect }
      assert_same(sctx2, s.context)
    end
  end

  def test_minmax_version
    # Assumption: OpenSSL supports DTLS 1.2, and it is enabled by default

    # Client supports DTLS 1.2 only
    cctx = OpenSSL::SSL::SSLContext.dtls
    cctx.min_version = cctx.max_version = OpenSSL::SSL::DTLS1_2_VERSION
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock, cctx) do |c, s|
        assert_equal("DTLSv1.2", c.ssl_version)
        assert_equal("DTLSv1.2", s.ssl_version)
      end
    end

    # Server supports up to DTLS 1.2
    sctx = make_server_context
    sctx.max_version = :DTLS1_2
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock, OpenSSL::SSL::SSLContext.dtls, sctx) do |c, s|
        assert_equal("DTLSv1.2", c.ssl_version)
        assert_equal("DTLSv1.2", s.ssl_version)
      end
    end
  end

  def test_minmax_version_dtls13
    # DTLS 1.3 was added in OpenSSL 4.1
    omit "DTLS 1.3 is not supported" unless openssl?(4, 1, 0)

    cctx = OpenSSL::SSL::SSLContext.dtls
    begin
      cctx.min_version = :DTLS1_3
    rescue OpenSSL::SSL::SSLError
      omit "DTLS 1.3 is disabled by a compile-time option"
    end
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock, cctx) do |c, s|
        assert_equal("DTLSv1.3", c.ssl_version)
        assert_equal("DTLSv1.3", s.ssl_version)

        c.syswrite("abc")
        assert_equal("abc", s.sysread(100))
        s.syswrite("def")
        assert_equal("def", c.sysread(100))
      end
    end
  end

  def test_srtp_profiles
    unless OpenSSL::SSL::SSLContext.method_defined?(:srtp_profiles=)
      omit "SRTP is disabled by a compile-time option"
    end

    cctx = OpenSSL::SSL::SSLContext.dtls
    assert_raise(OpenSSL::SSL::SSLError) { cctx.srtp_profiles = "BOGUS" }
    cctx.srtp_profiles = "SRTP_AES128_CM_SHA1_80"
    sctx = make_server_context
    sctx.srtp_profiles = "SRTP_AEAD_AES_128_GCM:SRTP_AES128_CM_SHA1_80"
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock, cctx, sctx) do |c, s|
        assert_equal("SRTP_AES128_CM_SHA1_80", c.srtp_profile)
        assert_equal("SRTP_AES128_CM_SHA1_80", s.srtp_profile)
      end
    end

    # The server is not configured for SRTP
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock, cctx) do |c, s|
        assert_nil(c.srtp_profile)
        assert_nil(s.srtp_profile)
      end
    end
  end

  def test_event_timeout
    socketpair do |csock, ssock|
      obj = make_io_like(ssock)
      sent = 0
      obj.define_singleton_method(:write_nonblock) { |str, **kwargs|
        sent += 1
        super(str, **kwargs)
      }
      c = OpenSSL::SSL::DTLSSocket.new(csock)
      s = OpenSSL::SSL::DTLSSocket.new(obj, make_server_context)
      assert_nil(s.event_timeout)
      assert_nil(s.handle_events)

      # The server sends its first flight, which the client does not answer
      assert_equal(:wait_readable, c.connect_nonblock(exception: false))
      while sent == 0
        ssock.wait_readable
        assert_equal(:wait_readable, s.accept_nonblock(exception: false))
      end
      flight = sent
      assert_kind_of(Float, s.event_timeout)

      # It is sent again when the timer expires
      sleep(s.event_timeout) while s.event_timeout > 0
      assert_nil(s.handle_events)
      assert_operator(sent, :>, flight)
      assert_equal(:wait_readable, s.accept_nonblock(exception: false))
    end
  end

  def test_retransmission
    socketpair do |csock, ssock|
      c = OpenSSL::SSL::DTLSSocket.new(csock)
      s = OpenSSL::SSL::DTLSSocket.new(ssock, make_server_context)
      server_proc = proc do
        # The first datagram from the client is lost
        ssock.wait_readable
        ssock.recv_nonblock(65536)
        s.accept
      end
      # Waking up to send the first flight again is not the timeout
      start_threads(server_proc) { c.connect(timeout: 10) }
      start_threads do
        c.syswrite("abc")
        assert_equal("abc", s.sysread(100))
      end
    end
  end

  def test_mtu
    sctx = make_server_context
    sctx.options |= OpenSSL::SSL::OP_NO_QUERY_MTU
    # The largest datagram that the server sends in the handshake
    max_sizes = [300, 1200].map do |mtu|
      socketpair do |csock, ssock|
        obj = make_io_like(ssock)
        sizes = []
        obj.define_singleton_method(:write_nonblock) { |str, **kwargs|
          sizes << str.bytesize
          super(str, **kwargs)
        }
        c = OpenSSL::SSL::DTLSSocket.new(csock)
        s = OpenSSL::SSL::DTLSSocket.new(obj, sctx)
        assert_raise(OpenSSL::SSL::SSLError) { s.mtu = 0 }
        s.mtu = mtu
        start_threads(proc { s.accept }) { c.connect }
        sizes.max
      end
    end
    assert_operator(max_sizes[0], :<=, 300)
    assert_operator(max_sizes[1], :>, 300)
    assert_operator(max_sizes[1], :<=, 1200)
  end

  def test_connect_timeout
    timeout_error = defined?(IO::TimeoutError) ? IO::TimeoutError : IOError

    # The server does not answer. The timeout is not put off until the timer
    # of the first flight expires, which is 1 second
    socketpair do |csock, ssock|
      ssl = OpenSSL::SSL::DTLSSocket.new(csock)
      start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
      assert_raise(timeout_error) { ssl.connect(timeout: 0.1) }
      taken = Process.clock_gettime(Process::CLOCK_MONOTONIC) - start
      assert_operator(taken, :>=, 0.1)
      assert_operator(taken, :<, 0.1 + EnvUtil.apply_timeout_scale(0.8))
    end
  end

  def test_read_with_timeout
    timeout_error = defined?(IO::TimeoutError) ? IO::TimeoutError : IOError

    # The underlying socket is always readable, but has nothing but datagrams
    # that DTLS discards
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock) do |c, s|
        ssock.define_singleton_method(:timeout) { 0.1 }
        ssock.define_singleton_method(:wait_readable) { |*|
          csock.send("junk", 0)
          self
        }
        assert_raise(timeout_error) { s.sysread(100) }
      end
    end

    # A record that arrives after the timeout is left for the next read
    socketpair do |csock, ssock|
      dtls_pair(csock, ssock) do |c, s|
        timeout = 0.1
        ssock.define_singleton_method(:timeout) { timeout }
        ssock.define_singleton_method(:wait_readable) { |*args|
          if timeout
            sleep(timeout + 0.05)
            c.syswrite("abc")
            nil
          else
            super(*args)
          end
        }
        assert_raise(timeout_error) { s.sysread(100) }
        timeout = nil
        assert_equal("abc", s.sysread(100))
      end
    end
  end

end

end
