# frozen_string_literal: true

require "bundler/fetcher/gem_remote_fetcher"

Bundler::TestCase.describe Bundler::RubygemsIntegration do
  context "#add_default_gems_to" do
    let(:bundled) { Gem::Specification.new("in-bundle", "2.0") }
    let(:default_spec) { Gem::Specification.new("not-in-bundle", "1.0") }
    let(:bundled_default_spec) { Gem::Specification.new("in-bundle", "1.0") }
    let(:loaded) { [] }
    let(:stub) do
      Struct.new(:name, :spec, :loaded) do
        def to_spec
          loaded << name
          spec
        end
      end
    end
    let(:bundled_stub) { stub.new("in-bundle", bundled_default_spec, loaded) }
    let(:default_stub) { stub.new("not-in-bundle", default_spec, loaded) }

    before do
      stub!(Bundler.rubygems, :default_stubs, [bundled_stub, default_stub])
    end

    it "keeps the bundle's spec and adds default gems the bundle does not have" do
      expect(Bundler.rubygems.add_default_gems_to([bundled])).to eq(
        "in-bundle" => bundled,
        "not-in-bundle" => default_spec
      )
    end

    it "does not load the full gemspec of a default gem the bundle already has" do
      Bundler.rubygems.add_default_gems_to([bundled])
      expect(loaded).to eq(["not-in-bundle"])
    end
  end

  context "#validate" do
    let(:spec) do
      Gem::Specification.new do |s|
        s.name = "to-validate"
        s.version = "1.0.0"
        s.summary = "To validate"
        s.authors = ["TODO"]
        s.loaded_from = __FILE__
      end
    end
    subject { Bundler.rubygems.validate(spec) }

    it "validates for resolution" do
      expect { subject }.not_to raise_error
      expect { spec.validate }.to raise_error(Gem::InvalidSpecificationException, /"TODO" is not an author/)
    end

    context "with an invalid spec" do
      before { spec.authors = [] }

      it "should raise a Gem::InvalidSpecificationException and produce a helpful warning message" do
        expect { subject }.to raise_error(Gem::InvalidSpecificationException,
          "The gemspec at #{__FILE__} is not valid. "\
          "Please fix this gemspec.\nThe validation error was 'authors may not be empty'\n")
      end
    end
  end

  describe "#spec_from_gem" do
    let(:path) { tmp("foo.gem").to_s }

    def write_gem(version)
      spec = Gem::Specification.new("foo", version) do |s|
        s.summary = "foo"
        s.authors = ["foo"]
      end
      Gem::DefaultUserInteraction.use_ui(Gem::SilentUI.new) do
        Gem::Package.build(spec, true, false, path)
      end
    end

    before do
      require "rubygems/package"
      FileUtils.mkdir_p(File.dirname(path))
      write_gem("1.0")
    end

    it "reads an unchanged file once and gives each caller a copy" do
      open_package = Gem::Package.method(:new)
      opened = stub!(Gem::Package, :new) {|*args| open_package.call(*args) }

      first = Bundler.rubygems.spec_from_gem(path)
      first.source = Bundler::Source::Rubygems.new
      first.loaded_from = "/elsewhere/foo.gemspec"
      first.dependencies << Gem::Dependency.new("bar")
      second = Bundler.rubygems.spec_from_gem(path)

      expect(opened).to eq([[path]])
      expect(second.full_name).to eq("foo-1.0")
      expect(second.source).not_to eq(first.source)
      expect(second.loaded_from).to be_nil
      expect(second.dependencies).to be_empty
    end

    it "reads the file again after it was replaced" do
      Bundler.rubygems.spec_from_gem(path)
      mtime = File.mtime(path)
      write_gem("2.0")
      File.utime(mtime + 10, mtime + 10, path)

      expect(Bundler.rubygems.spec_from_gem(path).version).to eq(Gem::Version.new("2.0"))
    end

    it "fails with a format error when the file is gone" do
      Bundler.rubygems.spec_from_gem(path)
      File.delete(path)

      expect { Bundler.rubygems.spec_from_gem(path) }.to raise_error(Gem::Package::FormatError)
    end

    it "verifies the file again after it was corrupted" do
      Bundler.rubygems.spec_from_gem(path)
      File.binwrite(path, "not a gem")

      expect { Bundler.rubygems.spec_from_gem(path) }.to raise_error(Gem::Package::Error)
    end
  end

  describe "#download_gem" do
    let(:cache_dir) { "#{Gem.path.first}/cache" }
    let(:spec) do
      spec = Gem::Specification.new("Foo", Gem::Version.new("2.5.2"))
      spec.remote = Bundler::Source::Rubygems::Remote.new(uri.to_s)
      spec
    end
    let(:fetcher) { Bundler::Fetcher::GemRemoteFetcher.new }

    # The first request fails, so that the message about the retry is printed.
    before { @requests = fake_server("/gems/Foo-2.5.2.gem" => [500, "the package"]) }

    def retry_message
      ui = record_ui { Bundler.rubygems.download_gem(spec, uri, cache_dir, fetcher) }
      expect(@requests.size).to eq(2)
      expect(ui.messages(:warn).size).to eq(1)
      ui.messages(:warn).first
    end

    context "when uri is public" do
      let(:uri) { Gem::URI.parse("https://foo.bar") }

      it "successfully downloads gem with retries" do
        expect(retry_message).to eq("Retrying download gem from #{uri}/ due to error (2/4): " \
          "Gem::RemoteFetcher::FetchError Bad response Internal Server Error 500 (#{uri}/gems/Foo-2.5.2.gem)")
        expect(File.binread("#{cache_dir}/Foo-2.5.2.gem")).to eq("the package")
      end
    end

    context "when uri contains userinfo part" do
      let(:uri) { Gem::URI.parse("https://#{userinfo}@foo.bar") }

      context "with user and password" do
        let(:userinfo) { "user:password" }

        it "successfully downloads gem with retries with filtered log" do
          expect(retry_message).to eq("Retrying download gem from https://user:REDACTED@foo.bar/ due to error (2/4): " \
            "Gem::RemoteFetcher::FetchError Bad response Internal Server Error 500 (https://user:REDACTED@foo.bar/gems/Foo-2.5.2.gem)")
          expect(File.binread("#{cache_dir}/Foo-2.5.2.gem")).to eq("the package")
        end
      end

      context "with token [as user]" do
        let(:userinfo) { "token" }

        it "successfully downloads gem with retries with filtered log" do
          expect(retry_message).to eq("Retrying download gem from https://REDACTED@foo.bar/ due to error (2/4): " \
            "Gem::RemoteFetcher::FetchError Bad response Internal Server Error 500 (https://REDACTED@foo.bar/gems/Foo-2.5.2.gem)")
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
