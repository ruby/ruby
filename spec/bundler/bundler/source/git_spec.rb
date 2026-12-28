# frozen_string_literal: true

RSpec.describe Bundler::Source::Git do
  before do
    ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
  end

  let(:uri) { "https://github.com/foo/bar.git" }
  let(:options) do
    { "uri" => uri }
  end

  let(:repository) { build_git("bar") }
  let(:revision) { repository.ref_for("HEAD") }

  subject { described_class.new(options) }

  describe "#to_s" do
    it "returns a description" do
      expect(subject.to_s).to eq "https://github.com/foo/bar.git"
    end

    context "when the URI contains credentials" do
      let(:uri) { "https://my-secret-token:x-oauth-basic@github.com/foo/bar.git" }

      it "filters credentials" do
        expect(subject.to_s).to eq "https://x-oauth-basic@github.com/foo/bar.git"
      end
    end

    context "when the source has a glob specifier" do
      let(:glob) { "bar/baz/*.gemspec" }
      let(:options) do
        { "uri" => uri, "glob" => glob }
      end

      it "includes it" do
        expect(subject.to_s).to eq "https://github.com/foo/bar.git (glob: bar/baz/*.gemspec)"
      end
    end

    context "when the source has a reference" do
      let(:uri) { file_uri_for(repository.path) }
      let(:options) do
        { "uri" => uri, "ref" => "v1.0.0" }
      end

      before do
        git "tag v1.0.0", repository.path
        subject.remote!
      end

      it "includes it" do
        expect(subject.to_s).to eq "#{uri} (at v1.0.0@#{revision[0..6]})"
      end
    end

    context "when the source has both reference and glob specifiers" do
      let(:uri) { file_uri_for(repository.path) }
      let(:options) do
        { "uri" => uri, "ref" => "v1.0.0", "glob" => "gems/foo/*.gemspec" }
      end

      before do
        git "tag v1.0.0", repository.path
        subject.remote!
      end

      it "includes both" do
        expect(subject.to_s).to eq "#{uri} (at v1.0.0@#{revision[0..6]}, glob: gems/foo/*.gemspec)"
      end
    end
  end

  describe "#locked_revision_checked_out?" do
    let(:uri) { file_uri_for(repository.path) }
    let(:options) do
      {
        "uri" => uri,
        "revision" => revision,
      }
    end

    before { subject.remote! }

    context "when the locked revision is checked out" do
      it "returns true" do
        subject.specs

        expect(subject.send(:locked_revision_checked_out?)).to be true
      end
    end

    context "when no revision is provided" do
      let(:options) do
        { "uri" => uri }
      end

      it "returns falsey value" do
        subject.specs

        expect(subject.send(:locked_revision_checked_out?)).to be_falsey
      end
    end

    context "when the git proxy revision is different than the git revision" do
      it "returns falsey value" do
        revision
        update_git "bar"
        Bundler.settings.temporary(disable_local_branch_check: true) do
          subject.local_override!(repository.path)
        end

        expect(subject.send(:locked_revision_checked_out?)).to be_falsey
      end
    end

    context "when the gem hasn't been installed" do
      it "returns falsey value" do
        expect(subject.send(:locked_revision_checked_out?)).to be_falsey
      end
    end
  end

  describe "#cache" do
    let(:uri) { file_uri_for(repository.path) }
    let(:options) do
      { "uri" => uri, "revision" => revision }
    end

    before do
      Bundler.settings.temporary(cache_all: true)
      subject.remote!
    end

    it "copies the repository only once when several gems share the same source" do
      spec = subject.specs.first
      subject.cache(spec)
      copy = bundled_app("vendor/cache/bar-1.0-#{revision[0..11]}")
      expect(copy.join("bar.gemspec")).to exist

      # Copying again would replace the whole directory.
      copy.join("marker").write("")
      subject.cache(spec)

      expect(copy.join("marker")).to exist
    end
  end

  describe "#load_gemspec" do
    let(:options) do
      { "uri" => uri, "revision" => "123abc" }
    end

    before do
      ENV["BUNDLE_GEMFILE"] = tmp("Gemfile").to_s
      allow(subject).to receive(:install_path).and_return(tmp("install/bar-123abc"))

      create_file(tmp("bar/bar.gemspec"), <<~GEMSPEC)
        Gem::Specification.new do |s|
          s.name = "bar"
          s.version = "1.0"
        end
      GEMSPEC
    end

    it "resolves a relative path against the root, not the gemspec directory" do
      spec = Dir.chdir(tmp) { subject.send(:load_gemspec, "bar/bar.gemspec") }

      expect(spec.name).to eq("bar")
      expect(spec.loaded_from).to eq(tmp("bar/bar.gemspec").to_s)
      expect(spec.full_gem_path).to eq(tmp("bar").to_s)
    end
  end
end
