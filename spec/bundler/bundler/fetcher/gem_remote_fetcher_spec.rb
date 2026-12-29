# frozen_string_literal: true

require "rubygems/remote_fetcher"
require "bundler/fetcher/gem_remote_fetcher"
require_relative "../../support/artifice/helpers/artifice"

Bundler::TestCase.describe Bundler::Fetcher::GemRemoteFetcher do
  describe "#initialize" do
    context "when ssl_ca_cert setting is not set" do
      it "does not append the setting to @cert_files" do
        cert_files = subject.instance_variable_get(:@cert_files)
        gem_cert_files = Gem::Request.get_cert_files
        expect(cert_files).to eq(gem_cert_files)
      end
    end

    context "when ssl_ca_cert setting is set" do
      let(:ca_cert_path) { "/path/to/ca_cert" }

      before do
        Bundler.settings.temporary(ssl_ca_cert: ca_cert_path)
      end

      it "appends the setting to @cert_files" do
        cert_files = subject.instance_variable_get(:@cert_files)
        gem_cert_files = Gem::Request.get_cert_files
        expect(cert_files).to eq(gem_cert_files + [ca_cert_path])
      end
    end
  end

  describe "Parallel download" do
    it "download using multiple connections from the pool" do
      unless Bundler.rubygems.provides?(">= 4.0.0.dev")
        skip "This example can only run when RubyGems supports multiple http connection pool"
      end

      require_relative "../../support/artifice/helpers/endpoint"

      responses = []

      foo_requested = Thread::Queue.new
      bar_served = Thread::Queue.new
      previous_client = Gem::Request::ConnectionPools.client
      dummy_endpoint = Class.new(Endpoint) do
        get "/foo" do
          foo_requested.push(true)
          # With a single connection, "/bar" can't be served before this gives up
          bar_served.pop(timeout: 10)

          responses << "foo"
        end

        get "/bar" do
          responses << "bar"

          bar_served.push(true)
        end
      end

      Artifice.activate_with(dummy_endpoint)
      Gem::Request::ConnectionPools.client = Gem::Net::HTTP

      first_request = Thread.new do
        subject.fetch_path("https://example.org/foo")
      end
      second_request = Thread.new do
        foo_requested.pop(timeout: 10) || raise("Timed out waiting for the request to /foo")
        subject.fetch_path("https://example.org/bar")
      end

      [first_request, second_request].each(&:join)

      expect(responses).to eq(["bar", "foo"])
    ensure
      Artifice.deactivate
      Gem::Request::ConnectionPools.client = previous_client
    end
  end
end
