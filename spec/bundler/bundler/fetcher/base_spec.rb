# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Fetcher::Base do
  let(:downloader)  { Bundler::Fetcher::Downloader.new(nil, 5) }
  let(:remote)      { Bundler::Source::Rubygems::Remote.new(remote_uri) }
  let(:remote_uri)  { Gem::URI("http://rubygems.org/") }
  let(:display_uri) { "http://sample_uri.com" }
  let(:gem_remote_fetcher) { nil }

  class TestClass < described_class; end

  subject { TestClass.new(downloader, remote, display_uri, gem_remote_fetcher) }

  describe "#initialize" do
    context "with the abstract Base class" do
      it "should raise an error" do
        expect { described_class.new(downloader, remote, display_uri, gem_remote_fetcher) }.to raise_error(RuntimeError, "Abstract class")
      end
    end

    context "with a class that inherits the Base class" do
      it "should set the passed attributes" do
        expect(subject.downloader).to eq(downloader)
        expect(subject.remote).to eq(remote)
        expect(subject.display_uri).to eq("http://sample_uri.com")
      end
    end
  end

  describe "#remote_uri" do
    it "should return the remote's uri" do
      expect(subject.remote_uri).to eq(remote_uri)
    end
  end

  describe "#fetch_uri" do
    context "when the remote uri's host is rubygems.org" do
      it "should create a copy of the remote uri with index.rubygems.org as the host" do
        fetched_uri = subject.fetch_uri
        expect(fetched_uri.host).to eq("index.rubygems.org")
        expect(fetched_uri).to_not be(remote.uri)
      end
    end

    context "when the remote uri's host is not rubygems.org" do
      let(:remote_uri) { Gem::URI("http://otherhost.org/") }

      it "should return the remote uri" do
        expect(subject.fetch_uri).to eq(Gem::URI("http://otherhost.org/"))
      end
    end

    it "memoizes the fetched uri" do
      expect(subject.fetch_uri).to be(subject.fetch_uri)
    end
  end

  describe "#available?" do
    it "should return whether the api is available" do
      expect(subject.available?).to be_truthy
    end
  end

  describe "#api_fetcher?" do
    it "should return false" do
      expect(subject.api_fetcher?).to be_falsey
    end
  end
end
