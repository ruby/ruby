# frozen_string_literal: true

require "bundler/fetcher/gem_remote_fetcher"

RSpec.describe Bundler::RubygemsIntegration do
  context "#add_default_gems_to" do
    let(:bundled) { Gem::Specification.new("in-bundle", "2.0") }
    let(:default_spec) { Gem::Specification.new("not-in-bundle", "1.0") }
    let(:bundled_default_spec) { Gem::Specification.new("in-bundle", "1.0") }
    let(:stub) { Struct.new(:name, :to_spec) }
    let(:bundled_stub) { stub.new("in-bundle", bundled_default_spec) }
    let(:default_stub) { stub.new("not-in-bundle", default_spec) }

    before do
      allow(Bundler.rubygems).to receive(:default_stubs).and_return([bundled_stub, default_stub])
    end

    it "keeps the bundle's spec and adds default gems the bundle does not have" do
      expect(Bundler.rubygems.add_default_gems_to([bundled])).to eq(
        "in-bundle" => bundled,
        "not-in-bundle" => default_spec
      )
    end

    it "does not load the full gemspec of a default gem the bundle already has" do
      expect(bundled_stub).not_to receive(:to_spec)
      Bundler.rubygems.add_default_gems_to([bundled])
    end
  end

  context "#validate" do
    let(:spec) do
      Gem::Specification.new do |s|
        s.name = "to-validate"
        s.version = "1.0.0"
        s.loaded_from = __FILE__
      end
    end
    subject { Bundler.rubygems.validate(spec) }

    it "validates for resolution" do
      expect(spec).to receive(:validate_for_resolution)
      subject
    end

    context "with an invalid spec" do
      before do
        expect(spec).to receive(:validate_for_resolution).
          and_raise(Gem::InvalidSpecificationException.new("TODO is not an author"))
      end

      it "should raise a Gem::InvalidSpecificationException and produce a helpful warning message" do
        expect { subject }.to raise_error(Gem::InvalidSpecificationException,
          "The gemspec at #{__FILE__} is not valid. "\
          "Please fix this gemspec.\nThe validation error was 'TODO is not an author'\n")
      end
    end
  end

  describe "#download_gem" do
    let(:bundler_retry) { double(Bundler::Retry) }
    let(:cache_dir) { "#{Gem.path.first}/cache" }
    let(:spec) do
      spec = Gem::Specification.new("Foo", Gem::Version.new("2.5.2"))
      spec.remote = Bundler::Source::Rubygems::Remote.new(uri.to_s)
      spec
    end
    let(:fetcher) { Bundler::Fetcher::GemRemoteFetcher.new }

    before { fake_server("/gems/Foo-2.5.2.gem" => "the package") }

    context "when uri is public" do
      let(:uri) { Gem::URI.parse("https://foo.bar") }

      it "successfully downloads gem with retries" do
        expect(Bundler::Retry).to receive(:new).with("download gem from #{uri}/").
          and_return(bundler_retry)
        expect(bundler_retry).to receive(:attempts).and_yield

        Bundler.rubygems.download_gem(spec, uri, cache_dir, fetcher)
        expect(File.binread("#{cache_dir}/Foo-2.5.2.gem")).to eq("the package")
      end
    end

    context "when uri contains userinfo part" do
      let(:uri) { Gem::URI.parse("https://#{userinfo}@foo.bar") }

      context "with user and password" do
        let(:userinfo) { "user:password" }

        it "successfully downloads gem with retries with filtered log" do
          expect(Bundler::Retry).to receive(:new).with("download gem from https://user:REDACTED@foo.bar/").
            and_return(bundler_retry)
          expect(bundler_retry).to receive(:attempts).and_yield

          Bundler.rubygems.download_gem(spec, uri, cache_dir, fetcher)
          expect(File.binread("#{cache_dir}/Foo-2.5.2.gem")).to eq("the package")
        end
      end

      context "with token [as user]" do
        let(:userinfo) { "token" }

        it "successfully downloads gem with retries with filtered log" do
          expect(Bundler::Retry).to receive(:new).with("download gem from https://REDACTED@foo.bar/").
            and_return(bundler_retry)
          expect(bundler_retry).to receive(:attempts).and_yield

          Bundler.rubygems.download_gem(spec, uri, cache_dir, fetcher)
          expect(File.binread("#{cache_dir}/Foo-2.5.2.gem")).to eq("the package")
        end
      end
    end
  end

  describe "#fetch_all_remote_specs" do
    let(:uri) { Gem::URI("https://example.com/") }
    let(:remote) { Bundler::Source::Rubygems::Remote.new(uri) }
    let(:fetcher) { Bundler::Fetcher.new(remote).gem_remote_fetcher }
    let(:specs_response) { ["specs"] }

    before do
      @requests = fake_server(
        "/specs.4.8.gz" => Gem::Util.gzip(Marshal.dump(specs_response)),
        "/prerelease_specs.4.8.gz" => Gem::Util.gzip(Marshal.dump(["prerelease_specs"]))
      )
    end

    context "when a rubygems source mirror is set" do
      let(:remote) { Bundler::Source::Rubygems::Remote.new(Gem::URI("http://zombo.com")) }

      before { Bundler.settings.temporary("mirror.http://zombo.com" => uri.to_s) }

      it "sets the 'X-Gemfile-Source' header containing the original source" do
        result = Bundler.rubygems.fetch_all_remote_specs(remote, fetcher)
        expect(result).to eq(%w[specs prerelease_specs])
        expect(@requests.map {|request| [request.host, request.env["HTTP_X_GEMFILE_SOURCE"]] }).to eq([["example.com", "http://zombo.com"]] * 2)
      end
    end

    context "when there is no rubygems source mirror set" do
      it "does not set the 'X-Gemfile-Source' header" do
        result = Bundler.rubygems.fetch_all_remote_specs(remote, fetcher)
        expect(result).to eq(%w[specs prerelease_specs])
        expect(@requests.map {|request| [request.host, request.env["HTTP_X_GEMFILE_SOURCE"]] }).to eq([["example.com", nil]] * 2)
      end
    end

    context "when loading an unexpected class" do
      let(:specs_response) { 3 }

      it "raises a MarshalError error" do
        expect { Bundler.rubygems.fetch_all_remote_specs(remote, fetcher) }.to raise_error(Bundler::MarshalError, /unexpected class/i)
      end
    end
  end
end
