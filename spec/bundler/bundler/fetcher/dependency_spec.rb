# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Fetcher::Dependency do
  let(:downloader)  { Bundler::Fetcher::Downloader.new(Bundler::Fetcher::ConnectionPools.new(size: 1, timeout: 1), 5) }
  let(:remote)      { Bundler::Source::Rubygems::Remote.new(Gem::URI("http://localhost:5000")) }
  let(:display_uri) { "http://sample_uri.com" }
  let(:gem_remote_fetcher) { nil }

  subject { described_class.new(downloader, remote, display_uri, gem_remote_fetcher) }

  def requested_gem_names
    @requests.map {|request| request.query_params[:gems].split(",") }
  end

  describe "#available?" do
    it "should be truthy" do
      requests = fake_server("/api/v1/dependencies" => "")
      expect(subject.available?).to be_truthy
      expect(requests.map(&:url)).to eq(["http://localhost:5000/api/v1/dependencies"])
    end

    context "when there is no network access" do
      before { fake_server("/api/v1/dependencies" => Errno::ECONNREFUSED.new) }

      it "should raise an HTTPError with the original message" do
        expect { subject.available? }.to raise_error(Bundler::HTTPError, /Could not reach host localhost:5000/)
      end
    end

    context "when authentication is required" do
      before { fake_server("/api/v1/dependencies" => 401) }

      it "should raise the original error" do
        expect { subject.available? }.to raise_error(Bundler::Fetcher::AuthenticationRequiredError,
          /Authentication is required for localhost/)
      end
    end

    context "when there is an http error" do
      before { fake_server("/api/v1/dependencies" => 500) }

      it "should be falsey" do
        expect(subject.available?).to be_falsey
      end
    end
  end

  describe "#api_fetcher?" do
    it "should return true" do
      expect(subject.api_fetcher?).to be_truthy
    end
  end

  describe "#specs" do
    let(:gem_names)            { %w[foo bar] }
    let(:full_dependency_list) { ["bar"] }
    let(:last_spec_list)       { [["boulder", gem_version1, "ruby", resque]] }
    let(:gem_version1)         { "1.0.0" }
    let(:resque)               { [["resque", ["req1"]]] }

    context "when there are given gem names that are not in the full dependency list" do
      let(:gem_version2) { "2.0.0" }
      let(:faraday)      { [["faraday", ["req2"]]] }

      before do
        top = { name: "top", number: gem_version2, platform: "ruby", dependencies: [["faraday", "req2"]] }
        @requests = fake_server("/api/v1/dependencies" => [Marshal.dump([top]), Marshal.dump([])])
      end

      it "should return a hash with the remote_uri and the list of specs" do
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to eq([
          ["top", gem_version2, "ruby", faraday],
          ["boulder", gem_version1, "ruby", resque],
        ])
        expect(requested_gem_names).to eq([["foo"], ["faraday"]])
      end
    end

    context "when all given gem names are in the full dependency list" do
      let(:gem_names)            { ["foo"] }
      let(:full_dependency_list) { %w[foo bar] }
      let(:last_spec_list)       { ["boulder"] }

      it "should return a hash with the remote_uri and the last spec list" do
        requests = fake_server({})
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to eq(["boulder"])
        expect(requests).to be_empty
      end
    end

    context "when a request fails" do
      it "should retry it" do
        requests = fake_server("/api/v1/dependencies" => [500, Marshal.dump([])])
        ui = record_ui do
          expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to eq(last_spec_list)
        end
        expect(requests.size).to eq(2)
        expect(ui.messages(:warn).size).to eq(1)
        expect(ui.messages(:warn).first).to start_with("Retrying dependency api due to error (2/4): ")
      end

      it "should not retry an error that bypasses retries" do
        requests = fake_server("/api/v1/dependencies" => 404)
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to be_nil
        expect(requests.size).to eq(1)
      end
    end

    context "logging" do
      before { fake_server("/api/v1/dependencies" => Marshal.dump([])) }

      context "with debug on" do
        it "should log the query list at debug level" do
          ui = record_ui(debug: true) { subject.specs(gem_names, full_dependency_list, last_spec_list) }
          expect(ui.messages(:debug).grep(/\AQuery List/)).to eq(["Query List: [\"foo\"]", "Query List: []"])
        end
      end

      context "with debug off" do
        it "should log at info level" do
          ui = record_ui(debug: false) { subject.specs(gem_names, full_dependency_list, last_spec_list) }
          expect(ui.calls(:info)).to eq([[".", false], [".", false]])
        end
      end
    end

    shared_examples_for "the error is properly handled" do
      before do
        Bundler.settings.temporary(retry: 0)
        fake_server("/api/v1/dependencies" => response)
      end

      it "should return nil" do
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to be_nil
      end

      context "debug logging is not on" do
        it "should log a new line to info" do
          ui = record_ui(debug: false) { subject.specs(gem_names, full_dependency_list, last_spec_list) }
          # The first new line is from Bundler::Retry.
          expect(ui.calls(:info)).to eq([[".", false], [""], [""]])
        end
      end

      it "should log the inability to fetch from API at debug level, and mention retrying" do
        ui = record_ui { subject.specs(gem_names, full_dependency_list, last_spec_list) }
        expect(ui.messages(:debug).grep_v(/\A(?:HTTP|Query) /)).to eq(["could not fetch from the dependency API, trying the full index"])
      end
    end

    context "when an HTTPError occurs" do
      let(:response) { 500 }

      it_behaves_like "the error is properly handled"
    end

    context "when a GemspecError occurs" do
      let(:response) { Bundler::GemspecError.new }

      it_behaves_like "the error is properly handled"
    end

    context "when a MarshalError occurs" do
      let(:response) { "not a marshal" }

      it_behaves_like "the error is properly handled"
    end
  end

  describe "#dependency_specs" do
    let(:gem_names)                { %w[foo bar bundler rubocop] }
    let(:gem_list)                 { [{ name: "foo", number: "1.0.0", platform: "ruby", dependencies: [["bar", "req1"]] }] }
    let(:formatted_specs_and_deps) { [[["foo", "1.0.0", "ruby", [["bar", ["req1"]]]]], ["bar"]] }

    before { @requests = fake_server("/api/v1/dependencies" => Marshal.dump(gem_list)) }

    it "should log the query list at debug level" do
      ui = record_ui { subject.dependency_specs(gem_names) }
      expect(ui.messages(:debug).grep_v(/\AHTTP /)).to eq(["Query Gemcutter Dependency Endpoint API: foo,bar,bundler,rubocop"])
    end

    it "should return formatted specs and a unique list of dependencies" do
      expect(subject.dependency_specs(gem_names)).to eq(formatted_specs_and_deps)
      expect(requested_gem_names).to eq([%w[bar bundler foo rubocop]])
    end
  end

  describe "#unmarshalled_dep_gems" do
    let(:gem_names) { Array.new(101) {|i| format("gem%03d", i) } }
    let(:dep_gems)  { gem_names.map {|name| { name: name, number: "1.0.0", platform: "ruby", dependencies: [] } } }

    before do
      gems = dep_gems
      @requests = fake_server(
        "/api/v1/dependencies" => lambda do |request|
          names = request.query_params[:gems].split(",")
          Marshal.dump(gems.select {|dep_gem| names.include?(dep_gem[:name]) })
        end
      )
    end

    it "should fetch dependencies from RubyGems and unmarshal them" do
      expect(subject.unmarshalled_dep_gems(gem_names)).to eq(dep_gems)
      expect(requested_gem_names).to eq([gem_names.first(100), gem_names.last(1)])
    end

    it "should fetch as many dependencies as specified" do
      Bundler.settings.temporary(api_request_size: 1) do
        expect(subject.unmarshalled_dep_gems(gem_names.first(2))).to eq(dep_gems.first(2))
      end
      expect(requested_gem_names).to eq([["gem000"], ["gem001"]])
    end

    it "should raise a MarshalError when the response has a class that is not safe to load" do
      fake_server("/api/v1/dependencies" => Marshal.dump([Object.new]))
      expect { subject.unmarshalled_dep_gems(["foo"]) }.to raise_error(Bundler::MarshalError)
    end
  end

  describe "#get_formatted_specs_and_deps" do
    let(:gem_list) do
      [
        {
          dependencies: {
            "resque" => "req3,req4",
          },
          name: "typhoeus",
          number: "1.0.1",
          platform: "ruby",
        },
        {
          dependencies: {
            "faraday" => "req1,req2",
          },
          name: "grape",
          number: "2.0.2",
          platform: "jruby",
        },
      ]
    end

    it "should return formatted specs and a unique list of dependencies" do
      spec_list, deps_list = subject.get_formatted_specs_and_deps(gem_list)
      expect(spec_list).to eq([["typhoeus", "1.0.1", "ruby", [["resque", ["req3,req4"]]]],
                               ["grape", "2.0.2", "jruby", [["faraday", ["req1,req2"]]]]])
      expect(deps_list).to eq(%w[resque faraday])
    end
  end

  describe "#dependency_api_uri" do
    let(:remote) { Bundler::Source::Rubygems::Remote.new(Gem::URI("http://gem-api.com")) }

    context "with gem names" do
      let(:gem_names) { %w[foo bar bundler rubocop] }

      it "should return an api calling uri with the gems in the query" do
        expect(subject.dependency_api_uri(gem_names).to_s).to eq(
          "http://gem-api.com/api/v1/dependencies?gems=bar%2Cbundler%2Cfoo%2Crubocop"
        )
      end
    end

    context "with no gem names" do
      let(:gem_names) { [] }

      it "should return an api calling uri with no query" do
        expect(subject.dependency_api_uri(gem_names).to_s).to eq(
          "http://gem-api.com/api/v1/dependencies"
        )
      end
    end
  end
end
