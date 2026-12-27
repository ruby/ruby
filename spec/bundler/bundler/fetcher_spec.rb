# frozen_string_literal: true

require "bundler/fetcher"

RSpec.describe Bundler::Fetcher do
  let(:uri) { Gem::URI("https://example.com") }
  let(:remote) { Bundler::Source::Rubygems::Remote.new(uri) }

  subject(:fetcher) { Bundler::Fetcher.new(remote) }

  before do
    unset_proxy_env
    ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
  end

  describe "#connection" do
    context "when Gem.configuration doesn't specify http_proxy" do
      it "specify no http_proxy" do
        expect(fetcher.http_proxy).to be_nil
      end
      it "consider environment vars when determine proxy" do
        with_env_vars("HTTP_PROXY" => "http://proxy-example.com") do
          expect(fetcher.http_proxy).to match(%r{http://proxy-example.com})
        end
      end
    end
    context "when Gem.configuration specifies http_proxy " do
      let(:proxy) { "http://proxy-example2.com" }
      before do
        gemrc({ "http_proxy" => proxy }.to_yaml)
      end
      it "consider Gem.configuration when determine proxy" do
        expect(fetcher.http_proxy).to match(%r{http://proxy-example2.com})
      end
      it "consider Gem.configuration when determine proxy" do
        with_env_vars("HTTP_PROXY" => "http://proxy-example.com") do
          expect(fetcher.http_proxy).to match(%r{http://proxy-example2.com})
        end
      end
      context "when the proxy is :no_proxy" do
        let(:proxy) { :no_proxy }
        it "does not set a proxy" do
          expect(fetcher.http_proxy).to be_nil
        end
      end
    end

    context "when a rubygems source mirror is set" do
      let(:remote) { Bundler::Source::Rubygems::Remote.new(Gem::URI("http://zombo.com")) }

      before { Bundler.settings.temporary("mirror.http://zombo.com" => uri.to_s) }

      it "sets the 'X-Gemfile-Source' header containing the original source" do
        expect(
          fetcher.send(:connection).override_headers["X-Gemfile-Source"]
        ).to eq("http://zombo.com")
      end

      it "stops sending the 'X-Gemfile-Source' header once a redirect leaves the origin" do
        require "rubygems/request"
        previous_client = Gem::Request::ConnectionPools.client
        require_relative "../support/artifice/helpers/endpoint"
        require_relative "../support/artifice/helpers/artifice"

        sent = []
        endpoint = Class.new(Endpoint) do
          get "/:hop" do
            sent << [request.host, env["HTTP_X_GEMFILE_SOURCE"]]
            case params[:hop]
            when "first" then redirect "https://gems.example.org/second"
            when "second" then redirect "https://cdn.example.org/third"
            when "third" then redirect "https://cdn.example.org/last"
            else "body"
            end
          end
        end

        Artifice.activate_with(endpoint)
        Gem::Request::ConnectionPools.client = Gem::Net::HTTP

        fetcher.send(:downloader).fetch(Gem::URI("https://gems.example.org/first"))

        expect(sent).to eq([
          ["gems.example.org", "http://zombo.com"],
          ["gems.example.org", "http://zombo.com"],
          ["cdn.example.org", nil],
          ["cdn.example.org", nil],
        ])
      ensure
        Artifice.deactivate
        Gem::Request::ConnectionPools.client = previous_client
      end
    end

    context "when there is no rubygems source mirror set" do
      it "does not set the 'X-Gemfile-Source' header" do
        expect(fetcher.send(:connection).override_headers["X-Gemfile-Source"]).to be_nil
      end
    end

    context "when there are proxy environment variable(s) set" do
      it "consider http_proxy" do
        with_env_vars("HTTP_PROXY" => "http://proxy-example3.com") do
          expect(fetcher.http_proxy).to match(%r{http://proxy-example3.com})
        end
      end
      it "consider no_proxy" do
        with_env_vars("HTTP_PROXY" => "http://proxy-example4.com", "NO_PROXY" => "example.com,.example.net") do
          expect(fetcher.http_proxy).to be_nil
        end
      end
      it "bypass proxy for every host when no_proxy is '*'" do
        with_env_vars("HTTP_PROXY" => "http://proxy-example5.com", "NO_PROXY" => "*") do
          expect(fetcher.http_proxy).to be_nil
        end
      end
    end

    def configured_connection
      http = Gem::Net::HTTP.new(uri.host, uri.port)
      fetcher.send(:connection).send(:configure_ssl, http)
      http
    end

    context "when no ssl configuration is set" do
      it "no cert" do
        expect(configured_connection.cert).to be_nil
        expect(configured_connection.key).to be_nil
      end
    end

    context "when bunder ssl configuration is set" do
      before do
        cert = File.join(Spec::Path.tmpdir, "cert")
        File.open(cert, "w") {|f| f.write "PEM" }
        Bundler.settings.temporary(ssl_client_cert: cert)
        expect(OpenSSL::X509::Certificate).to receive(:new).with("PEM").and_return("cert")
        expect(OpenSSL::PKey).to receive(:read).with("PEM").and_return("key")
      end
      after do
        FileUtils.rm File.join(Spec::Path.tmpdir, "cert")
      end
      it "use bundler configuration" do
        connection = configured_connection
        expect(connection.cert).to eq("cert")
        expect(connection.key).to eq("key")
      end
    end

    context "when gem ssl configuration is set" do
      before do
        cert = tmp("client.pem")
        cert.write("PEM")
        gemrc({ ssl_client_cert: cert.to_s, ssl_ca_cert: "ca" }.to_yaml)
        expect(OpenSSL::X509::Certificate).to receive(:new).with("PEM").and_return("cert")
        expect(OpenSSL::PKey).to receive(:read).with("PEM").and_return("key")
        store = double("ca store")
        expect(store).to receive(:add_file)
        expect(OpenSSL::X509::Store).to receive(:new).and_return(store)
      end
      it "use gem configuration" do
        connection = configured_connection
        expect(connection.cert).to eq("cert")
        expect(connection.key).to eq("key")
      end
    end
  end

  describe "#user_agent" do
    it "builds user_agent with current ruby version and Bundler settings" do
      Bundler.settings.temporary(foo: 1, bar: 1)
      expect(fetcher.user_agent).to match(%r{bundler/(\d.)})
      expect(fetcher.user_agent).to match(%r{rubygems/(\d.)})
      expect(fetcher.user_agent).to match(%r{ruby/(\d.)})
      expect(fetcher.user_agent).to match(%r{options/bar,foo})
    end

    it "strips userinfo from settings keys that embed a URI" do
      Bundler.settings.temporary(
        "foo" => 1,
        "mirror.http://user:token@example.org/" => "http://localhost",
        "mirror.https://token@example.net/" => "http://localhost"
      )
      options = fetcher.user_agent.split(" ").find {|x| x.start_with?("options/") }

      expect(options).not_to include("token")
      expect(options).not_to include("user:")
      expect(options).to include("mirror.http://example.org/")
      expect(options).to include("mirror.https://example.net/")
      expect(options).to include("foo")
    end

    describe "include CI information" do
      it "from one CI" do
        with_env_vars("CI" => nil, "JENKINS_URL" => "foo") do
          ci_part = fetcher.user_agent.split(" ").find {|x| x.start_with?("ci/") }
          cis = ci_part.split("/").last.split(",")
          expect(cis).to include("jenkins")
          expect(cis).not_to include("ci")
        end
      end

      it "from many CI" do
        with_env_vars("CI" => "true", "SEMAPHORE" => nil, "TRAVIS" => "foo", "GITLAB_CI" => "gitlab", "CI_NAME" => "MY_ci") do
          ci_part = fetcher.user_agent.split(" ").find {|x| x.start_with?("ci/") }
          cis = ci_part.split("/").last.split(",")
          expect(cis).to include("ci")
          expect(cis).to include("gitlab")
          expect(cis).to include("my_ci")
          expect(cis).to include("travis")
          expect(cis).not_to include("semaphore")
        end
      end
    end
  end

  describe "#fetch_spec" do
    let(:name) { "name" }
    let(:version) { "1.3.17" }
    let(:platform) { "platform" }
    let(:gemspec_path) { "/quick/Marshal.4.8/name-1.3.17-platform.gemspec.rz" }

    context "when attempting to load a Gem::Specification" do
      let(:spec) { Gem::Specification.new(name, version) }
      let(:downloaded_data) { Zlib::Deflate.deflate(Marshal.dump(spec)) }

      it "returns the spec" do
        requests = fake_server(gemspec_path => downloaded_data)
        result = fetcher.fetch_spec([name, version, platform])
        expect(result).to eq(spec)
        expect(requests.size).to eq(1)
      end
    end

    context "when the download fails transiently" do
      let(:spec) { Gem::Specification.new(name, version) }
      let(:downloaded_data) { Zlib::Deflate.deflate(Marshal.dump(spec)) }

      it "retries the download and returns the spec" do
        requests = fake_server(gemspec_path => [500, downloaded_data])

        result = fetcher.fetch_spec([name, version, platform])
        expect(result).to eq(spec)
        expect(requests.size).to eq(2)
      end

      it "does not retry an error that bypasses retries" do
        requests = fake_server(gemspec_path => 401)

        expect { fetcher.fetch_spec([name, version, platform]) }.
          to raise_error(Bundler::Fetcher::AuthenticationRequiredError)
        expect(requests.size).to eq(1)
      end
    end

    context "when attempting to load an unexpected class" do
      let(:downloaded_data) { Zlib::Deflate.deflate(Marshal.dump(3)) }

      it "raises a HTTPError error" do
        requests = fake_server(gemspec_path => downloaded_data)
        expect { fetcher.fetch_spec([name, version, platform]) }.to raise_error(Bundler::HTTPError, /Gemspec .* contained invalid data/i)
        expect(requests.size).to eq(1)
      end
    end
  end

  context "with a gem server" do
    let(:info) { "---\n1.2.3 |\n" }
    let(:compact_index) do
      {
        "/versions" => "created_at: 2026-01-01T00:00:00Z\n---\nname 1.2.3 #{Digest::MD5.hexdigest(info)}\n",
        "/info/name" => info,
      }
    end
    let(:dependency_api) { { "/api/v1/dependencies" => Marshal.dump([]) } }
    let(:full_index) do
      {
        "/specs.4.8.gz" => Gem::Util.gzip(Marshal.dump([["name", Gem::Version.new("1.2.3"), "ruby"]])),
        "/prerelease_specs.4.8.gz" => Gem::Util.gzip(Marshal.dump([])),
      }
    end

    describe "#specs_with_retry" do
      it "picks the first fetcher that works" do
        requests = fake_server(compact_index.merge(dependency_api, full_index))

        specs = fetcher.specs_with_retry(["name"], Bundler::Source::Rubygems.new)

        expect(specs.map(&:full_name)).to eq(["name-1.2.3"])
        expect(requests.map(&:path_info)).to eq(["/versions", "/info/name"])
      end

      context "when APIs are not available" do
        it "uses the index" do
          requests = fake_server(full_index)

          specs = fetcher.specs_with_retry(["name"], Bundler::Source::Rubygems.new)

          expect(specs.map(&:full_name)).to eq(["name-1.2.3"])
          expect(requests.map(&:path_info)).to eq(["/versions", "/api/v1/dependencies", "/specs.4.8.gz", "/prerelease_specs.4.8.gz"])
        end
      end
    end

    describe "#api_fetcher?" do
      context "when an api fetcher is available" do
        it "is truthy" do
          fake_server(compact_index.merge(full_index))
          expect(fetcher).to be_api_fetcher
        end
      end

      context "when only the index fetcher is available" do
        it "is falsey" do
          fake_server(full_index)
          expect(fetcher).not_to be_api_fetcher
        end
      end
    end
  end
end
