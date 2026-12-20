# frozen_string_literal: true

require_relative "helper"

require "rubygems/remote_fetcher"
require "rubygems/package"

class TestGemRemoteFetcher < Gem::TestCase
  include Gem::DefaultUserInteraction

  def setup
    super

    @cache_dir = File.join @gemhome, "cache"

    # TODO: why does the remote fetcher need it written to disk?
    @a1, @a1_gem = util_gem "a", "1" do |s|
      s.executables << "a_bin"
    end

    @a1.loaded_from = File.join(@gemhome, "specifications", @a1.full_name)

    Gem::RemoteFetcher.fetcher = nil
    @stub_ui = Gem::MockGemUi.new
    @fetcher = Gem::RemoteFetcher.fetcher
  end

  def test_self_fetcher
    fetcher = Gem::RemoteFetcher.fetcher
    refute_nil fetcher
    assert_kind_of Gem::RemoteFetcher, fetcher
  end

  def test_self_fetcher_with_proxy
    proxy_uri = "http://proxy.example.com"
    Gem.configuration[:http_proxy] = proxy_uri
    Gem::RemoteFetcher.fetcher = nil

    fetcher = Gem::RemoteFetcher.fetcher

    refute_nil fetcher
    assert_kind_of Gem::RemoteFetcher, fetcher
    assert_equal proxy_uri, fetcher.instance_variable_get(:@proxy).to_s
  ensure
    Gem.configuration[:http_proxy] = nil
  end

  def test_fetch_path_bad_uri
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    e = assert_raise ArgumentError do
      @fetcher.fetch_path("gems.example.com/yaml", nil, true)
    end

    assert_equal "uri scheme is invalid: nil", e.message
  end

  def test_cache_update_path
    uri = Gem::URI "http://example/file"
    path = File.join @tempdir, "file"

    fetcher = fake_fetcher(uri.to_s, "hello")

    data = fetcher.cache_update_path uri, path

    assert_equal "hello", data

    assert_equal "hello", File.read(path)
  end

  def test_cache_update_path_with_utf8_internal_encoding
    with_internal_encoding("UTF-8") do
      uri = Gem::URI "http://example/file"
      path = File.join @tempdir, "file"
      data = String.new("\xC8").force_encoding(Encoding::BINARY)

      fetcher = fake_fetcher(uri.to_s, data)

      written_data = fetcher.cache_update_path uri, path

      assert_equal data, written_data
      assert_equal data, File.binread(path)
    end
  end

  def test_cache_update_path_no_update
    uri = Gem::URI "http://example/file"
    path = File.join @tempdir, "file"

    fetcher = fake_fetcher(uri.to_s, "hello")

    data = fetcher.cache_update_path uri, path, false

    assert_equal "hello", data

    assert_path_not_exist path
  end

  def test_cache_update_path_overwrites_existing_file
    uri = Gem::URI "http://example/file"
    path = File.join @tempdir, "file"

    # Create existing file with old content
    File.write(path, "old content")
    assert_equal "old content", File.read(path)

    fetcher = fake_fetcher(uri.to_s, "new content")

    data = fetcher.cache_update_path uri, path

    assert_equal "new content", data
    assert_equal "new content", File.read(path)
  end

  def test_download
    a1_data = File.open @a1_gem, "rb", &:read
    a1_url = "http://gems.example.com/gems/a-1.gem"

    fetcher = fake_fetcher(a1_url, a1_data)

    a1_cache_gem = @a1.cache_file
    assert_equal a1_cache_gem, fetcher.download(@a1, "http://gems.example.com")
    assert_equal a1_url, fetcher.paths.last
    assert File.exist?(a1_cache_gem)
  end

  def test_download_and_install_content_addressed_gem
    require "digest"

    ca_spec, ca_gem = util_gem "a", "1" do |s|
      s.required_ruby_version = "~> 3.4.0"
      s.platform = "x86_64-linux"
    end

    address = Digest::SHA256.file(ca_gem).hexdigest[0, 10]
    ca_spec.content_address = address
    gem_data = File.binread ca_gem
    gem_url = "http://gems.example.com/gems/a-1-#{address}.gem"
    fetcher = fake_fetcher(gem_url, gem_data)

    gem_path = fetcher.download(ca_spec, "http://gems.example.com")
    installed_spec = Gem::Installer.at(gem_path, install_dir: @gemhome, force: true).install

    assert_equal gem_url, fetcher.paths.last
    assert_equal address, installed_spec.content_address
    assert_equal "a-1-#{address}", installed_spec.full_name
    assert_path_exist installed_spec.full_gem_path
  end

  def test_download_with_auth
    a1_data = File.open @a1_gem, "rb", &:read
    a1_url = "http://user:password@gems.example.com/gems/a-1.gem"

    fetcher = fake_fetcher(a1_url, a1_data)

    a1_cache_gem = @a1.cache_file
    assert_equal a1_cache_gem, fetcher.download(@a1, "http://user:password@gems.example.com")
    assert_equal a1_url, fetcher.paths.last
    assert File.exist?(a1_cache_gem)
  end

  def test_download_with_token
    a1_data = File.open @a1_gem, "rb", &:read
    a1_url = "http://token@gems.example.com/gems/a-1.gem"

    fetcher = fake_fetcher(a1_url, a1_data)

    a1_cache_gem = @a1.cache_file
    assert_equal a1_cache_gem, fetcher.download(@a1, "http://token@gems.example.com")
    assert_equal a1_url, fetcher.paths.last
    assert File.exist?(a1_cache_gem)
  end

  def test_download_with_x_oauth_basic
    a1_data = File.open @a1_gem, "rb", &:read
    a1_url = "http://token:x-oauth-basic@gems.example.com/gems/a-1.gem"

    fetcher = fake_fetcher(a1_url, a1_data)

    a1_cache_gem = @a1.cache_file
    assert_equal a1_cache_gem, fetcher.download(@a1, "http://token:x-oauth-basic@gems.example.com")
    assert_equal a1_url, fetcher.paths.last
    assert File.exist?(a1_cache_gem)
  end

  def test_download_with_encoded_auth
    a1_data = File.open @a1_gem, "rb", &:read
    a1_url = "http://user:%25pas%25sword@gems.example.com/gems/a-1.gem"

    fetcher = fake_fetcher(a1_url, a1_data)

    a1_cache_gem = @a1.cache_file
    assert_equal a1_cache_gem, fetcher.download(@a1, "http://user:%25pas%25sword@gems.example.com")
    assert_equal a1_url, fetcher.paths.last
    assert File.exist?(a1_cache_gem)
  end

  def test_download_cached
    FileUtils.mv @a1_gem, @cache_dir

    inst = Gem::RemoteFetcher.fetcher

    assert_equal @a1.cache_file, inst.download(@a1, "http://gems.example.com")
  end

  def test_download_cached_with_matching_checksum
    FileUtils.mv @a1_gem, @cache_dir
    checksum = Digest::SHA256.file(@a1.cache_file).hexdigest

    fetcher = Gem::RemoteFetcher.fetcher
    def fetcher.fetch_path(uri, *rest)
      raise "unexpected fetch of #{uri}"
    end

    assert_equal @a1.cache_file, fetcher.download(@a1, "http://gems.example.com", checksum: checksum)
  end

  def test_download_cached_with_other_checksum
    a1_data = Gem.read_binary @a1_gem
    File.binwrite @a1.cache_file, "a-1.gem from another source"

    fetched = []
    fetcher = Gem::RemoteFetcher.fetcher
    fetcher.define_singleton_method(:fetch_path) do |uri, mtime = nil, *|
      fetched << uri.to_s
      mtime ? nil : a1_data # a server answering If-Modified-Since with 304
    end

    checksum = Digest::SHA256.hexdigest(a1_data)

    assert_equal @a1.cache_file, fetcher.download(@a1, "http://gems.example.com", checksum: checksum)
    assert_equal ["http://gems.example.com/gems/a-1.gem"], fetched
    assert_equal a1_data, Gem.read_binary(@a1.cache_file)
  end

  def test_download_with_other_checksum
    a1_data = Gem.read_binary @a1_gem

    fetcher = Gem::RemoteFetcher.fetcher
    fetcher.define_singleton_method(:fetch_path) {|*| a1_data }

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.download(@a1, "http://gems.example.com", checksum: "0" * 64)
    end

    assert_equal "SHA256 checksum mismatch for a-1.gem (http://gems.example.com/gems/a-1.gem)", e.message
    assert_path_not_exist @a1.cache_file
  end

  def test_download_cached_with_other_checksum_keeps_cache_on_failure
    a1_data = Gem.read_binary @a1_gem
    File.binwrite @a1.cache_file, "a-1.gem from another source"

    fetcher = Gem::RemoteFetcher.fetcher
    responses = [a1_data, Gem::RemoteFetcher::FetchError.new("connection reset", "http://gems.example.com/gems/a-1.gem")]
    fetcher.define_singleton_method(:fetch_path) do |*|
      response = responses.shift
      raise response if response.is_a?(Exception)
      response
    end

    2.times do
      assert_raise Gem::RemoteFetcher::FetchError do
        fetcher.download(@a1, "http://gems.example.com", checksum: "0" * 64)
      end

      assert_equal "a-1.gem from another source", Gem.read_binary(@a1.cache_file)
    end
  end

  def test_download_local
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")
    FileUtils.mv @a1_gem, @tempdir
    local_path = File.join @tempdir, @a1.file_name
    inst = nil

    Dir.chdir @tempdir do
      inst = Gem::RemoteFetcher.fetcher
    end

    assert_equal @a1.cache_file, inst.download(@a1, local_path)
  end

  def test_download_local_space
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")
    space_path = File.join @tempdir, "space path"
    FileUtils.mkdir space_path
    FileUtils.mv @a1_gem, space_path
    local_path = File.join space_path, @a1.file_name
    inst = nil

    Dir.chdir @tempdir do
      inst = Gem::RemoteFetcher.fetcher
    end

    assert_equal @a1.cache_file, inst.download(@a1, local_path)
  end

  def test_download_install_dir
    a1_data = File.open @a1_gem, "rb", &:read
    a1_url = "http://gems.example.com/gems/a-1.gem"

    fetcher = fake_fetcher(a1_url, a1_data)

    install_dir = File.join @tempdir, "more_gems"

    a1_cache_gem = File.join install_dir, "cache", @a1.file_name
    FileUtils.mkdir_p(File.dirname(a1_cache_gem))
    actual = fetcher.download(@a1, "http://gems.example.com", install_dir)

    assert_equal a1_cache_gem, actual
    assert_equal a1_url, fetcher.paths.last

    assert File.exist?(a1_cache_gem)
  end

  unless Gem.win_platform? || Process.uid.zero? # File.chmod doesn't work
    def test_download_local_read_only
      omit "doesn't work if tempdir has +" if @tempdir.include?("+")
      FileUtils.mv @a1_gem, @tempdir
      local_path = File.join @tempdir, @a1.file_name
      inst = nil
      FileUtils.chmod 0o555, @a1.cache_dir
      begin
        FileUtils.mkdir_p File.join(Gem.user_dir, "cache")
      rescue StandardError
        nil
      end
      FileUtils.chmod 0o555, File.join(Gem.user_dir, "cache")

      Dir.chdir @tempdir do
        inst = Gem::RemoteFetcher.fetcher
      end

      assert_equal(File.join(@tempdir, @a1.file_name),
                   inst.download(@a1, local_path))
    ensure
      if local_path
        FileUtils.chmod 0o755, File.join(Gem.user_dir, "cache")
        FileUtils.chmod 0o755, @a1.cache_dir
      end
    end

    def test_download_read_only
      FileUtils.chmod 0o555, @a1.cache_dir
      FileUtils.chmod 0o555, @gemhome

      fetcher = Gem::RemoteFetcher.fetcher
      def fetcher.fetch_path(uri, *rest)
        File.read File.join(@test_gem_dir, "a-1.gem")
      end
      fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

      fetcher.download(@a1, "http://gems.example.com")
      a1_cache_gem = File.join Gem.user_dir, "cache", @a1.file_name
      assert File.exist? a1_cache_gem
    ensure
      FileUtils.chmod 0o755, @gemhome
      FileUtils.chmod 0o755, @a1.cache_dir
    end
  end

  def test_download_content_addressed_gem_does_not_fall_back_to_platform_name
    ca_spec, = util_gem "a", "1" do |s|
      s.required_ruby_version = "~> 3.4.0"
      s.platform = "x86_64-linux"
    end
    ca_spec.content_address = "abcdef12"

    fetcher = Gem::RemoteFetcher.fetcher
    def fetcher.fetch_path(uri, *rest)
      @tried_uris ||= []
      @tried_uris << uri.to_s
      raise Gem::RemoteFetcher::FetchError.new("not found", uri)
    end

    assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.download(ca_spec, "http://gems.example.com")
    end

    tried_uris = fetcher.instance_variable_get(:@tried_uris)
    assert_equal ["http://gems.example.com/gems/a-1-abcdef12.gem"], tried_uris
    assert_path_not_exist ca_spec.cache_file
  end

  def test_download_does_not_retry_identical_alternate_name
    a1_spec, = util_gem "a", "1" do |s|
      s.platform = "x86_64-linux"
    end

    fetcher = Gem::RemoteFetcher.fetcher
    def fetcher.fetch_path(uri, *rest)
      @tried_uris ||= []
      @tried_uris << uri.to_s
      raise Gem::RemoteFetcher::FetchError.new("not found", uri)
    end

    assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.download(a1_spec, "http://gems.example.com")
    end

    tried_uris = fetcher.instance_variable_get(:@tried_uris)
    assert_equal ["http://gems.example.com/gems/a-1-x86_64-linux.gem"], tried_uris
  end

  def test_download_platform_legacy
    original_platform = "old-platform"

    e1, e1_gem = util_gem "e", "1" do |s|
      s.platform = Gem::Platform::CURRENT
      s.instance_variable_set :@original_platform, original_platform
    end
    e1.loaded_from = File.join(@gemhome, "specifications", e1.full_name)

    e1_data = File.open e1_gem, "rb", &:read

    fetcher = Gem::RemoteFetcher.fetcher
    def fetcher.fetch_path(uri, *rest)
      @call_count ||= 0
      @call_count += 1
      raise Gem::RemoteFetcher::FetchError.new("error", uri) if @call_count == 1
      @test_data
    end
    fetcher.instance_variable_set(:@test_data, e1_data)

    e1_cache_gem = e1.cache_file

    assert_equal e1_cache_gem, fetcher.download(e1, "http://gems.example.com")

    assert File.exist?(e1_cache_gem)
  end

  def test_download_same_file
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")
    FileUtils.mv @a1_gem, @tempdir
    local_path = File.join @tempdir, @a1.file_name
    inst = nil

    Dir.chdir @tempdir do
      inst = Gem::RemoteFetcher.fetcher
    end

    cache_path = @a1.cache_file
    FileUtils.mv local_path, cache_path

    gem = Gem::Package.new cache_path

    assert_equal cache_path, inst.download(gem.spec, cache_path)
  end

  def test_download_unsupported
    inst = Gem::RemoteFetcher.fetcher

    e = assert_raise ArgumentError do
      inst.download @a1, "ftp://gems.rubyforge.org"
    end

    assert_equal "unsupported URI scheme ftp", e.message
  end

  def test_download_to_cache
    @a2, @a2_gem = util_gem "a", "2"

    util_setup_spec_fetcher @a1, @a2
    @fetcher.instance_variable_set :@a1, @a1
    @fetcher.instance_variable_set :@a2, @a2
    def @fetcher.fetch_path(uri, mtime = nil, head = false)
      case uri.request_uri
      when /#{@a1.spec_name}/ then
        Gem.deflate Marshal.dump @a1
      when /#{@a2.spec_name}/ then
        Gem.deflate Marshal.dump @a2
      else
        uri.to_s
      end
    end

    gem = Gem::RemoteFetcher.fetcher.download_to_cache dep "a"

    assert_equal @a2.file_name, File.basename(gem)
  end

  def test_fetch_path_gzip
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime, head = nil)
      Gem::Util.gzip "foo"
    end

    assert_equal "foo", fetcher.fetch_path(@uri + "foo.gz")
  end

  def test_fetch_path_gzip_unmodified
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime, head = nil)
      nil
    end

    assert_nil fetcher.fetch_path(@uri + "foo.gz", Time.at(0))
  end

  def test_fetch_path_io_error
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(*)
      raise EOFError
    end

    url = "http://example.com/uri"

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_path url
    end

    assert_equal "EOFError: EOFError (#{url})", e.message
    assert_equal url, e.uri
  end

  def test_fetch_path_socket_error
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime, head = nil)
      raise SocketError
    end

    url = "http://example.com/uri"

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_path url
    end

    assert_equal "SocketError: SocketError (#{url})", e.message
    assert_equal url, e.uri
  end

  def test_fetch_path_system_call_error
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime = nil, head = nil)
      raise Errno::ECONNREFUSED, "connect(2)"
    end

    url = "http://example.com/uri"

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_path url
    end

    assert_match(/ECONNREFUSED:.*connect\(2\) \(#{Regexp.escape url}\)\z/,
                 e.message)
    assert_equal url, e.uri
  end

  def test_fetch_path_timeout_error
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime = nil, head = nil)
      raise Gem::Timeout::Error, "timed out"
    end

    url = "http://example.com/uri"

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_path url
    end

    assert_match(/Gem::Timeout::Error: timed out \(#{Regexp.escape url}\)\z/,
                 e.message)
    assert_equal url, e.uri
  end

  def test_fetch_path_getaddrinfo_error
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime = nil, head = nil)
      raise SocketError, "getaddrinfo: nodename nor servname provided"
    end

    url = "http://example.com/uri"

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_path url
    end

    assert_match(/SocketError: getaddrinfo: nodename nor servname provided \(#{Regexp.escape url}\)\z/,
                 e.message)
    assert_equal url, e.uri
  end

  def test_fetch_path_openssl_ssl_sslerror
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime = nil, head = nil)
      raise OpenSSL::SSL::SSLError
    end

    url = "http://example.com/uri"

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_path url
    end

    assert_equal "OpenSSL::SSL::SSLError: OpenSSL::SSL::SSLError (#{url})", e.message
    assert_equal url, e.uri
  end

  def test_fetch_path_unmodified
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    def fetcher.fetch_http(uri, mtime, head = nil)
      nil
    end

    assert_nil fetcher.fetch_path(Gem::URI.parse(@gem_repo), Time.at(0))
  end

  def test_fetch_http
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      url = "http://gems.example.com/redirect"
      if defined? @requested
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      else
        @requested = true
        res = Gem::Net::HTTPMovedPermanently.new nil, 301, nil
        res.add_field "Location", url
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse(url)

    assert_equal "real_path", data
  end

  def test_fetch_http_redirects
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      url = "http://gems.example.com/redirect"
      res = Gem::Net::HTTPMovedPermanently.new nil, 301, nil
      res.add_field "Location", url
      res
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "too many redirects (#{url})", e.message
  end

  def test_fetch_http_redirects_relative_location
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "https://gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      (@requested ||= []) << uri.to_s
      if @requested.size > 1
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      else
        res = Gem::Net::HTTPPermanentRedirect.new nil, 308, nil
        res.add_field "Location", "/real"
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse(url)

    assert_equal "real_path", data
    assert_equal [url, "https://gems.example.com/real"], fetcher.instance_variable_get(:@requested)
  end

  def test_fetch_http_redirects_keep_userinfo_on_same_host
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "https://user:pass@gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      (@requested ||= []) << uri.to_s
      if @requested.size > 1
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      else
        res = Gem::Net::HTTPFound.new nil, 302, nil
        res.add_field "Location", "https://gems.example.com/real"
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse(url)

    assert_equal "real_path", data
    assert_equal [url, "https://user:pass@gems.example.com/real"], fetcher.instance_variable_get(:@requested)
  end

  def test_fetch_http_redirects_drop_userinfo_on_another_port
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "https://user:pass@gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      (@requested ||= []) << uri.to_s
      if @requested.size > 1
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      else
        res = Gem::Net::HTTPFound.new nil, 302, nil
        res.add_field "Location", "https://gems.example.com:8443/real"
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse(url)

    assert_equal "real_path", data
    assert_equal [url, "https://gems.example.com:8443/real"], fetcher.instance_variable_get(:@requested)
  end

  def test_fetch_http_redirects_drop_userinfo_on_another_scheme
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://user:pass@gems.example.com:8080/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      (@requested ||= []) << uri.to_s
      if @requested.size > 1
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      else
        res = Gem::Net::HTTPFound.new nil, 302, nil
        res.add_field "Location", "https://gems.example.com:8080/real"
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse(url)

    assert_equal "real_path", data
    assert_equal [url, "https://gems.example.com:8080/real"], fetcher.instance_variable_get(:@requested)
  end

  def test_fetch_http_redirects_keep_gemfile_source_on_same_origin
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    source = "https://user:pass@source.example.com/"
    fetcher.headers["X-Gemfile-Source"] = source

    def fetcher.request(uri, request_class, last_modified = nil)
      req = request_class.new uri.request_uri
      yield req
      (@sent ||= []) << req["X-Gemfile-Source"]
      if @sent.size > 1
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      else
        res = Gem::Net::HTTPFound.new nil, 302, nil
        res.add_field "Location", "https://gems.example.com/real"
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse("https://gems.example.com/redirect")

    assert_equal "real_path", data
    assert_equal [source, source], fetcher.instance_variable_get(:@sent)
  end

  def test_fetch_http_redirects_drop_gemfile_source_on_another_origin
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    source = "https://user:pass@source.example.com/"
    fetcher.headers["X-Gemfile-Source"] = source

    def fetcher.request(uri, request_class, last_modified = nil)
      req = request_class.new uri.request_uri
      yield req
      (@sent ||= []) << req["X-Gemfile-Source"]
      case @sent.size
      when 1
        res = Gem::Net::HTTPFound.new nil, 302, nil
        res.add_field "Location", "https://gems.example.com:8443/redirect"
      when 2
        res = Gem::Net::HTTPFound.new nil, 302, nil
        res.add_field "Location", "https://gems.example.com:8443/real"
      else
        res = Gem::Net::HTTPOK.new nil, 200, nil
        def res.body
          "real_path"
        end
      end
      res
    end

    data = fetcher.fetch_http Gem::URI.parse("https://gems.example.com/redirect")

    assert_equal "real_path", data
    assert_equal [source, nil, nil], fetcher.instance_variable_get(:@sent)
  end

  def test_fetch_http_redirects_to_non_https_redacts_location
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "https://gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      res = Gem::Net::HTTPFound.new nil, 302, nil
      res.add_field "Location", "http://user:secret@mirror.example.com/real"
      res
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "redirecting to non-https resource: http://user:REDACTED@mirror.example.com/real (#{url})", e.message
  end

  def test_fetch_http_redirects_without_location
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/redirect"

    def fetcher.request(uri, request_class, last_modified = nil)
      res = Gem::Net::HTTPMovedPermanently.new nil, 301, nil
      res
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "redirecting but no redirect location was given (#{url})", e.message
  end

  def test_request_block
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher

    assert_throws :block_called do
      fetcher.request Gem::URI("http://example"), Gem::Net::HTTP::Get do |req|
        assert_kind_of Gem::Net::HTTPGenericRequest, req
        throw :block_called
      end
    end
  end

  def test_yaml_error_on_size
    use_ui @stub_ui do
      fetcher = Gem::RemoteFetcher.new nil
      @fetcher = fetcher
      assert_error { fetcher.size }
    end
  end

  def test_download_with_global_gem_cache
    # Use a temp directory to safely test global cache behavior
    test_cache_dir = File.join(@tempdir, "global_gem_cache_test")

    Gem.stub :global_gem_cache_path, test_cache_dir do
      Gem.configuration.global_gem_cache = true

      # Use the real RemoteFetcher with stubbed fetch_path
      fetcher = Gem::RemoteFetcher.fetcher
      def fetcher.fetch_path(uri, *rest)
        File.binread File.join(@test_gem_dir, "a-1.gem")
      end
      fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

      # With global cache enabled, gem goes directly to global cache
      global_cache_gem = File.join(test_cache_dir, @a1.file_name)
      assert_equal global_cache_gem, fetcher.download(@a1, "http://gems.example.com")
      assert File.exist?(global_cache_gem), "Gem should be in global cache"
    end
  ensure
    Gem.configuration.global_gem_cache = false
  end

  def test_download_uses_global_gem_cache
    # Use a temp directory to safely test global cache behavior
    test_cache_dir = File.join(@tempdir, "global_gem_cache_test")

    Gem.stub :global_gem_cache_path, test_cache_dir do
      Gem.configuration.global_gem_cache = true

      # Pre-populate global cache
      FileUtils.mkdir_p test_cache_dir
      global_cache_gem = File.join(test_cache_dir, @a1.file_name)
      FileUtils.cp @a1_gem, global_cache_gem

      fetcher = Gem::RemoteFetcher.fetcher

      # Should return global cache path without downloading
      result = fetcher.download(@a1, "http://gems.example.com")
      assert_equal global_cache_gem, result
    end
  ensure
    Gem.configuration.global_gem_cache = false
  end

  def test_download_without_global_gem_cache
    # Use a temp directory to safely test global cache behavior
    test_cache_dir = File.join(@tempdir, "global_gem_cache_test")

    Gem.stub :global_gem_cache_path, test_cache_dir do
      Gem.configuration.global_gem_cache = false

      # Use the real RemoteFetcher with stubbed fetch_path
      fetcher = Gem::RemoteFetcher.fetcher
      def fetcher.fetch_path(uri, *rest)
        File.binread File.join(@test_gem_dir, "a-1.gem")
      end
      fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

      a1_cache_gem = @a1.cache_file
      assert_equal a1_cache_gem, fetcher.download(@a1, "http://gems.example.com")

      # Verify gem was NOT copied to global cache
      global_cache_gem = File.join(test_cache_dir, @a1.file_name)
      refute File.exist?(global_cache_gem), "Gem should not be copied to global cache when disabled"
    end
  end

  def test_download_with_global_gem_cache_fetches_to_current_directory
    test_cache_dir = File.join(@tempdir, "global_gem_cache_test")

    Gem.stub :global_gem_cache_path, test_cache_dir do
      Gem.configuration.global_gem_cache = true

      fetcher = Gem::RemoteFetcher.fetcher
      def fetcher.fetch_path(uri, *rest)
        File.binread File.join(@test_gem_dir, "a-1.gem")
      end
      fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

      fetch_dir = File.join @tempdir, "fetch_dir"
      FileUtils.mkdir_p fetch_dir

      # gem fetch downloads into the current directory, see fetch_command
      fetched_gem = Dir.chdir fetch_dir do
        fetcher.download(@a1, "http://gems.example.com", fetch_dir)
      end

      assert_equal File.join(fetch_dir, @a1.file_name), fetched_gem
      assert File.exist?(fetched_gem)
      refute File.exist?(test_cache_dir),
             "gem fetch output should not be diverted to the global cache"
    end
  ensure
    Gem.configuration.global_gem_cache = false
  end

  def test_download_local_takes_the_source_permissions_through_the_umask
    omit "File.chmod doesn't work on Windows" if Gem.win_platform?
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")

    FileUtils.mv @a1_gem, @tempdir
    local_path = File.join @tempdir, @a1.file_name
    FileUtils.chmod 0o666, local_path
    inst = nil

    Dir.chdir @tempdir do
      inst = Gem::RemoteFetcher.fetcher
    end

    assert_equal @a1.cache_file, inst.download(@a1, local_path)
    assert_equal 0o666 & ~File.umask, File.stat(@a1.cache_file).mode & 0o777
  end

  def test_download_local_keeps_a_restrictive_source_permission
    omit "File.chmod doesn't work on Windows" if Gem.win_platform?
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")

    FileUtils.mv @a1_gem, @tempdir
    local_path = File.join @tempdir, @a1.file_name
    FileUtils.chmod 0o600, local_path
    inst = nil

    Dir.chdir @tempdir do
      inst = Gem::RemoteFetcher.fetcher
    end

    # a mode the writer would not produce on its own, so dropping the chmod
    # would show up here
    assert_equal @a1.cache_file, inst.download(@a1, local_path)
    assert_equal 0o600, File.stat(@a1.cache_file).mode & 0o777
  end

  def test_download_local_keeps_the_replaced_cache_file_permissions
    omit "File.chmod doesn't work on Windows" if Gem.win_platform?
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")

    FileUtils.mv @a1_gem, @tempdir
    local_path = File.join @tempdir, @a1.file_name
    FileUtils.chmod 0o666, local_path
    inst = nil

    FileUtils.mkdir_p File.dirname(@a1.cache_file)
    FileUtils.touch @a1.cache_file
    FileUtils.chmod 0o640, @a1.cache_file

    Dir.chdir @tempdir do
      inst = Gem::RemoteFetcher.fetcher
    end

    assert_equal @a1.cache_file, inst.download(@a1, local_path)
    assert_equal 0o640, File.stat(@a1.cache_file).mode & 0o777
  end

  def test_download_to_current_directory_reached_through_a_symlink
    omit "symlinks are not usable on Windows" if Gem.win_platform?

    fetch_dir = File.join @tempdir, "fetch_dir"
    FileUtils.mkdir_p fetch_dir
    linked_dir = File.join @tempdir, "linked_dir"
    File.symlink fetch_dir, linked_dir

    fetcher = Gem::RemoteFetcher.fetcher
    def fetcher.fetch_path(uri, *rest)
      File.binread File.join(@test_gem_dir, "a-1.gem")
    end
    fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

    # gem fetch passes the working directory as install_dir, and the two can
    # name the same directory through different paths
    fetched_gem = Dir.chdir fetch_dir do
      fetcher.download(@a1, "http://gems.example.com", linked_dir)
    end

    assert_equal File.join(linked_dir, @a1.file_name), fetched_gem
    assert File.exist?(fetched_gem)
  end

  def test_download_local_with_global_gem_cache
    omit "doesn't work if tempdir has +" if @tempdir.include?("+")
    test_cache_dir = File.join(@tempdir, "global_gem_cache_test")

    Gem.stub :global_gem_cache_path, test_cache_dir do
      Gem.configuration.global_gem_cache = true

      FileUtils.mv @a1_gem, @tempdir
      local_path = File.join @tempdir, @a1.file_name
      inst = nil

      Dir.chdir @tempdir do
        inst = Gem::RemoteFetcher.fetcher
      end

      assert_equal @a1.cache_file, inst.download(@a1, local_path)
      refute File.exist?(test_cache_dir),
             "local gems should not be copied to the global cache"
    end
  ensure
    Gem.configuration.global_gem_cache = false
  end

  def test_download_file_scheme_with_global_gem_cache
    test_cache_dir = File.join(@tempdir, "global_gem_cache_test")

    Gem.stub :global_gem_cache_path, test_cache_dir do
      Gem.configuration.global_gem_cache = true

      repo_dir = File.join @tempdir, "repo"
      FileUtils.mkdir_p File.join(repo_dir, "gems")
      FileUtils.cp @a1_gem, File.join(repo_dir, "gems", @a1.file_name)

      uri_path = repo_dir.start_with?("/") ? repo_dir : "/#{repo_dir}"
      inst = Gem::RemoteFetcher.fetcher

      assert_equal @a1.cache_file, inst.download(@a1, "file://#{uri_path}")
      assert File.exist?(@a1.cache_file)
      refute File.exist?(test_cache_dir),
             "local gems should not be copied to the global cache"
    end
  ensure
    Gem.configuration.global_gem_cache = false
  end

  unless Gem.win_platform? || Process.uid.zero? # File.chmod doesn't work
    def test_download_with_global_gem_cache_not_writable
      test_cache_dir = File.join(@tempdir, "global_gem_cache_test")
      FileUtils.mkdir_p test_cache_dir
      FileUtils.chmod 0o555, test_cache_dir

      Gem.stub :global_gem_cache_path, test_cache_dir do
        Gem.configuration.global_gem_cache = true

        fetcher = Gem::RemoteFetcher.fetcher
        def fetcher.fetch_path(uri, *rest)
          File.binread File.join(@test_gem_dir, "a-1.gem")
        end
        fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

        a1_cache_gem = @a1.cache_file
        assert_equal a1_cache_gem, fetcher.download(@a1, "http://gems.example.com")
        assert File.exist?(a1_cache_gem)
        assert_empty Dir.children(test_cache_dir)
      end
    ensure
      FileUtils.chmod 0o755, test_cache_dir if File.exist?(test_cache_dir)
      Gem.configuration.global_gem_cache = false
    end

    def test_download_with_global_gem_cache_not_creatable
      parent_dir = File.join(@tempdir, "global_gem_cache_parent")
      FileUtils.mkdir_p parent_dir
      FileUtils.chmod 0o555, parent_dir
      test_cache_dir = File.join(parent_dir, "gems")

      Gem.stub :global_gem_cache_path, test_cache_dir do
        Gem.configuration.global_gem_cache = true

        fetcher = Gem::RemoteFetcher.fetcher
        def fetcher.fetch_path(uri, *rest)
          File.binread File.join(@test_gem_dir, "a-1.gem")
        end
        fetcher.instance_variable_set(:@test_gem_dir, File.dirname(@a1_gem))

        a1_cache_gem = @a1.cache_file
        assert_equal a1_cache_gem, fetcher.download(@a1, "http://gems.example.com")
        assert File.exist?(a1_cache_gem)
        refute File.exist?(test_cache_dir)
      end
    ensure
      FileUtils.chmod 0o755, parent_dir if File.exist?(parent_dir)
      Gem.configuration.global_gem_cache = false
    end

    def test_download_local_replaces_read_only_cache_file
      omit "doesn't work if tempdir has +" if @tempdir.include?("+")
      FileUtils.mv @a1_gem, @tempdir
      local_path = File.join @tempdir, @a1.file_name
      inst = nil

      FileUtils.mkdir_p File.dirname(@a1.cache_file)
      FileUtils.touch @a1.cache_file
      FileUtils.chmod 0o444, @a1.cache_file

      Dir.chdir @tempdir do
        inst = Gem::RemoteFetcher.fetcher
      end

      # the atomic replacement of the cache copy must not depend on the
      # permissions of the previous file
      assert_equal @a1.cache_file, inst.download(@a1, local_path)
      assert_equal File.binread(local_path), File.binread(@a1.cache_file)
    ensure
      FileUtils.chmod 0o644, @a1.cache_file if File.exist?(@a1.cache_file)
    end
  end

  def test_fetch_http_with_custom_error_header
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/error"

    def fetcher.request(uri, request_class, last_modified = nil)
      res = Gem::Net::HTTPBadRequest.new nil, 403, "Forbidden"
      res.add_field "X-Error-Message", "Component blocked by policy"
      res
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "Bad response Component blocked by policy 403 (#{url})", e.message
  end

  def test_fetch_http_cleans_control_characters_from_custom_error_header
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/error"

    def fetcher.request(uri, request_class, last_modified = nil)
      res = Gem::Net::HTTPInternalServerError.new nil, 500, "Internal Server Error"
      res.add_field "X-Error-Message", "\e]0;title\a\e[2Jblocked"
      res
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "Bad response .]0;title..[2Jblocked 500 (#{url})", e.message
  end

  def test_fetch_http_cleans_control_characters_from_reason_phrase
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/error"

    def fetcher.request(uri, request_class, last_modified = nil)
      Gem::Net::HTTPInternalServerError.new nil, 500, "\e[2KInstalled"
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "Bad response .[2KInstalled 500 (#{url})", e.message
  end

  def test_fetch_http_without_custom_error_header
    fetcher = Gem::RemoteFetcher.new nil
    @fetcher = fetcher
    url = "http://gems.example.com/error"

    def fetcher.request(uri, request_class, last_modified = nil)
      res = Gem::Net::HTTPBadRequest.new nil, 403, "Forbidden"
      res
    end

    e = assert_raise Gem::RemoteFetcher::FetchError do
      fetcher.fetch_http Gem::URI.parse(url)
    end

    assert_equal "Bad response Forbidden 403 (#{url})", e.message
  end

  private

  def assert_error(exception_class = Exception)
    got_exception = false

    begin
      yield
    rescue exception_class
      got_exception = true
    end

    assert got_exception, "Expected exception conforming to #{exception_class}"
  end

  def fake_fetcher(url, data)
    original_fetcher = Gem::RemoteFetcher.fetcher
    fetcher = Gem::FakeFetcher.new
    fetcher.data[url] = data
    Gem::RemoteFetcher.fetcher = fetcher
  ensure
    Gem::RemoteFetcher.fetcher = original_fetcher
  end
end
