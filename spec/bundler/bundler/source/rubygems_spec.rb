# frozen_string_literal: true

RSpec.describe Bundler::Source::Rubygems do
  before do
    ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
  end

  describe "caches" do
    it "includes Bundler.app_cache" do
      expect(subject.caches).to include(Bundler.app_cache)
    end

    it "includes GEM_PATH entries" do
      Gem.path.each do |path|
        expect(subject.caches).to include(File.expand_path("#{path}/cache"))
      end
    end

    it "is an array of strings or pathnames" do
      subject.caches.each do |cache|
        expect([String, Pathname]).to include(cache.class)
      end
    end
  end

  describe "#add_remote" do
    context "when the source is an HTTP(s) URI with no host" do
      it "raises error" do
        expect { subject.add_remote("https:rubygems.org") }.to raise_error(ArgumentError)
      end
    end
  end

  describe "#hash" do
    it "is the same for sources that differ only in credentials" do
      with_credentials = described_class.new("remotes" => ["https://user:pass@gems.example.com/"])
      without_credentials = described_class.new("remotes" => ["https://gems.example.com/"])

      expect(with_credentials.eql?(without_credentials)).to be(true)
      expect(with_credentials.hash).to eq(without_credentials.hash)
      expect([with_credentials, without_credentials].uniq.size).to eq(1)
    end
  end

  describe "#backfill_created_at" do
    it "gives an installed build the publish date of its own platform" do
      remote = Struct.new(:full_name, :created_at, :remote)
      installed = Struct.new(:full_name, :created_at).new("foo-1.0.0-x86_64-linux")
      index = [
        remote.new("foo-1.0.0-x86_64-linux", Time.utc(2026, 2, 1)),
        remote.new("foo-1.0.0", Time.utc(2026, 1, 1)),
      ]
      subject.remote!

      snapshot = subject.send(:collect_remote_created_at, index)
      subject.send(:backfill_created_at, [installed], snapshot)

      expect(installed.created_at).to eq(Time.utc(2026, 2, 1))
    end
  end

  describe "#no_remotes?" do
    context "when no remote provided" do
      it "returns a truthy value" do
        expect(described_class.new("remotes" => []).no_remotes?).to be_truthy
      end
    end

    context "when a remote provided" do
      it "returns a falsey value" do
        expect(described_class.new("remotes" => ["https://rubygems.org"]).no_remotes?).to be_falsey
      end
    end
  end

  describe "#eql?" do
    it "compares a source with itself without building its remotes" do
      source = described_class.new("remotes" => ["https://user:pass@gems.example.com/"])

      expect(source).not_to receive(:credless_remotes)
      expect(source.eql?(source)).to be true
    end
  end

  describe "#clear_cache" do
    it "invalidates memoized indexes so subsequent reads rebuild them" do
      source = described_class.new

      first_specs = source.specs
      first_installed = source.send(:installed_specs)
      first_default = source.send(:default_specs)
      first_cached = source.send(:cached_specs)

      expect(source.specs).to equal(first_specs)
      expect(source.send(:installed_specs)).to equal(first_installed)
      expect(source.send(:default_specs)).to equal(first_default)
      expect(source.send(:cached_specs)).to equal(first_cached)

      source.clear_cache

      expect(source.specs).not_to equal(first_specs)
      expect(source.send(:installed_specs)).not_to equal(first_installed)
      expect(source.send(:default_specs)).not_to equal(first_default)
      expect(source.send(:cached_specs)).not_to equal(first_cached)
    end

    it "reflects newly-discovered installed gems after clear_cache" do
      source = described_class.new
      foo = Gem::Specification.new("foo", "1.0.0")
      bar = Gem::Specification.new("bar", "1.0.0")

      allow(Bundler.rubygems).to receive(:installed_specs).and_return([foo])
      expect(source.send(:installed_specs).search("bar")).to be_empty

      allow(Bundler.rubygems).to receive(:installed_specs).and_return([foo, bar])
      expect(source.send(:installed_specs).search("bar")).to be_empty

      source.clear_cache

      expect(source.send(:installed_specs).search("bar")).not_to be_empty
    end
  end

  describe "log debug information" do
    it "log the time spent downloading and installing a gem" do
      build_repo2 do
        build_gem "warning"
      end

      gemfile_content = <<~G
        source "https://gem.repo2"
        gem "warning"
      G

      stdout = install_gemfile(gemfile_content, env: { "DEBUG" => "1" })

      expect(stdout).to match(/Downloaded warning in: \d+\.\d+s/)
      expect(stdout).to match(/Installed warning in: \d+\.\d+s/)
    end
  end
end
