# frozen_string_literal: true

RSpec.describe Bundler::Fetcher::Dependency do
  let(:downloader)  { Bundler::Fetcher::Downloader.new(Bundler::Fetcher::ConnectionPools.new(size: 1, timeout: 1), 5) }
  let(:remote)      { Bundler::Source::Rubygems::Remote.new(Gem::URI("http://localhost:5000")) }
  let(:display_uri) { "http://sample_uri.com" }
  let(:gem_remote_fetcher) { nil }

  subject { described_class.new(downloader, remote, display_uri, gem_remote_fetcher) }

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
    let(:bundler_retry)        { double(:bundler_retry) }
    let(:gem_version1)         { "1.0.0" }
    let(:resque)               { [["resque", ["req1"]]] }
    let(:remote_uri)           { "http://remote-uri.org" }

    before do
      allow(Bundler::Retry).to receive(:new).with("dependency api", Bundler::Fetcher::FAIL_ERRORS).and_return(bundler_retry)
      allow(bundler_retry).to receive(:attempts) {|&block| block.call }
      allow(subject).to receive(:log_specs) {}
      allow(subject).to receive(:remote_uri).and_return(remote_uri)
    end

    context "when there are given gem names that are not in the full dependency list" do
      let(:spec_list)        { [["top", gem_version2, "ruby", faraday]] }
      let(:deps_list)        { [] }
      let(:dependency_specs) { [spec_list, deps_list] }
      let(:gem_version2)     { "2.0.0" }
      let(:faraday)          { [["faraday", ["req2"]]] }

      before { allow(subject).to receive(:dependency_specs).with(["foo"]).and_return(dependency_specs) }

      it "should return a hash with the remote_uri and the list of specs" do
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to eq([
          ["top", gem_version2, "ruby", faraday],
          ["boulder", gem_version1, "ruby", resque],
        ])
      end
    end

    context "when all given gem names are in the full dependency list" do
      let(:gem_names)            { ["foo"] }
      let(:full_dependency_list) { %w[foo bar] }
      let(:last_spec_list)       { ["boulder"] }

      it "should return a hash with the remote_uri and the last spec list" do
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to eq(["boulder"])
      end
    end

    context "logging" do
      before { allow(subject).to receive(:log_specs).and_call_original }

      context "with debug on" do
        before do
          allow(subject).to receive(:dependency_specs).with(["foo"]).and_return([[], []])
        end

        it "should log the query list at debug level" do
          ui = record_ui(debug: true) { subject.specs(gem_names, full_dependency_list, last_spec_list) }
          expect(ui.calls(:debug)).to eq([["Query List: [\"foo\"]"], ["Query List: []"]])
        end
      end

      context "with debug off" do
        before do
          allow(subject).to receive(:dependency_specs).with(["foo"]).and_return([[], []])
        end

        it "should log at info level" do
          ui = record_ui(debug: false) { subject.specs(gem_names, full_dependency_list, last_spec_list) }
          expect(ui.calls(:info)).to eq([[".", false], [".", false]])
        end
      end
    end

    shared_examples_for "the error is properly handled" do
      it "should return nil" do
        expect(subject.specs(gem_names, full_dependency_list, last_spec_list)).to be_nil
      end

      context "debug logging is not on" do
        it "should log a new line to info" do
          ui = record_ui(debug: false) { subject.specs(gem_names, full_dependency_list, last_spec_list) }
          expect(ui.calls(:info)).to eq([[""]])
        end
      end
    end

    shared_examples_for "the error is logged" do
      it "should log the inability to fetch from API at debug level, and mention retrying" do
        ui = record_ui { subject.specs(gem_names, full_dependency_list, last_spec_list) }
        expect(ui.calls(:debug)).to eq([["could not fetch from the dependency API, trying the full index"]])
      end
    end

    context "when an HTTPError occurs" do
      before { allow(subject).to receive(:dependency_specs) { raise Bundler::HTTPError.new } }

      it_behaves_like "the error is properly handled"
      it_behaves_like "the error is logged"
    end

    context "when a GemspecError occurs" do
      before { allow(subject).to receive(:dependency_specs) { raise Bundler::GemspecError.new } }

      it_behaves_like "the error is properly handled"
      it_behaves_like "the error is logged"
    end

    context "when a MarshalError occurs" do
      before { allow(subject).to receive(:dependency_specs) { raise Bundler::MarshalError.new } }

      it_behaves_like "the error is properly handled"
      it_behaves_like "the error is logged"
    end
  end

  describe "#dependency_specs" do
    let(:gem_names)                { [%w[foo bar], %w[bundler rubocop]] }
    let(:gem_list)                 { [{ name: "foo", number: "1.0.0", platform: "ruby", dependencies: [["bar", "req1"]] }] }
    let(:formatted_specs_and_deps) { [[["foo", "1.0.0", "ruby", [["bar", ["req1"]]]]], ["bar"]] }

    before do
      allow(subject).to receive(:unmarshalled_dep_gems).with(gem_names).and_return(gem_list)
      allow(subject).to receive(:get_formatted_specs_and_deps).with(gem_list).and_return(formatted_specs_and_deps)
    end

    it "should log the query list at debug level" do
      ui = record_ui { subject.dependency_specs(gem_names) }
      expect(ui.calls(:debug)).to eq([["Query Gemcutter Dependency Endpoint API: foo,bar,bundler,rubocop"]])
    end

    it "should return formatted specs and a unique list of dependencies" do
      expect(subject.dependency_specs(gem_names)).to eq(formatted_specs_and_deps)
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

    def requested_gem_names
      @requests.map {|request| request.query_params[:gems].split(",") }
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
    let(:uri) { Gem::URI("http://gem-api.com") }

    context "with gem names" do
      let(:gem_names) { %w[foo bar bundler rubocop] }

      before { allow(subject).to receive(:fetch_uri).and_return(uri) }

      it "should return an api calling uri with the gems in the query" do
        expect(subject.dependency_api_uri(gem_names).to_s).to eq(
          "http://gem-api.com/api/v1/dependencies?gems=bar%2Cbundler%2Cfoo%2Crubocop"
        )
      end
    end

    context "with no gem names" do
      let(:gem_names) { [] }

      before { allow(subject).to receive(:fetch_uri).and_return(uri) }

      it "should return an api calling uri with no query" do
        expect(subject.dependency_api_uri(gem_names).to_s).to eq(
          "http://gem-api.com/api/v1/dependencies"
        )
      end
    end
  end
end
