# frozen_string_literal: true

require "rubygems/credential_store"
require_relative "../../../support/fake_credential_backend"

RSpec.describe Bundler::Source::Git::GitProxy do
  let(:path) { Pathname("path") }
  let(:uri) { "https://github.com/ruby/rubygems.git" }
  let(:ref) { nil }
  let(:branch) { nil }
  let(:tag) { nil }
  let(:options) { { "ref" => ref, "branch" => branch, "tag" => tag }.compact }
  let(:revision) { nil }
  let(:git_source) { nil }
  let(:clone_result) { double(Process::Status, success?: true) }
  let(:fail_result) { double(Process::Status, success?: false) }
  let(:base_clone_args) { ["clone", "--bare", "--no-hardlinks", "--quiet", "--no-tags", "--depth", "1", "--single-branch"] }
  let(:base_fetch_args) { ["fetch", "--force", "--quiet", "--no-tags", "--depth", "1"] }
  subject(:git_proxy) { described_class.new(path, uri, options, revision, git_source) }

  context "with explicit ref" do
    context "with branch only" do
      let(:branch) { "main" }
      it "sets explicit ref to branch" do
        expect(git_proxy.explicit_ref).to eq(branch)
      end
    end

    context "with ref only" do
      let(:ref) { "HEAD" }
      it "sets explicit ref to ref" do
        expect(git_proxy.explicit_ref).to eq(ref)
      end
    end

    context "with tag only" do
      let(:tag) { "v1.0" }
      it "sets explicit ref to ref" do
        expect(git_proxy.explicit_ref).to eq(tag)
      end
    end

    context "with tag and branch" do
      let(:tag) { "v1.0" }
      let(:branch) { "main" }
      it "raises error" do
        expect { git_proxy }.to raise_error(Bundler::Source::Git::AmbiguousGitReference)
      end
    end

    context "with tag and ref" do
      let(:tag) { "v1.0" }
      let(:ref) { "HEAD" }
      it "raises error" do
        expect { git_proxy }.to raise_error(Bundler::Source::Git::AmbiguousGitReference)
      end
    end

    context "with branch and ref" do
      let(:branch) { "main" }
      let(:ref) { "HEAD" }
      it "honors ref over branch" do
        expect(git_proxy.explicit_ref).to eq(ref)
      end
    end
  end

  context "with configured credentials" do
    it "adds username and password to URI" do
      Bundler.settings.temporary(uri => "u:p") do
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", "https://u:p@github.com/ruby/rubygems.git", path.to_s], nil).and_return(["", "", clone_result])
        subject.checkout
      end
    end

    it "adds username and password to URI for host" do
      Bundler.settings.temporary("github.com" => "u:p") do
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", "https://u:p@github.com/ruby/rubygems.git", path.to_s], nil).and_return(["", "", clone_result])
        subject.checkout
      end
    end

    it "does not add username and password to mismatched URI" do
      Bundler.settings.temporary("https://u:p@github.com/ruby/rubygems-mismatch.git" => "u:p") do
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", uri, path.to_s], nil).and_return(["", "", clone_result])
        subject.checkout
      end
    end

    it "keeps original userinfo" do
      Bundler.settings.temporary("github.com" => "u:p") do
        original = "https://orig:info@github.com/ruby/rubygems.git"
        git_proxy = described_class.new(Pathname("path"), original, options)
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", original, path.to_s], nil).and_return(["", "", clone_result])
        git_proxy.checkout
      end
    end
  end

  context "with credentials in the credential store" do
    let(:fake_store) { Gem::CredentialStore.new(backend: FakeCredentialBackend.new) }

    before do
      Gem::CredentialStore.instance = fake_store
      fake_store.set(Bundler::Settings.key_for("github.com"), "u:p")
    end

    after { Gem::CredentialStore.reset! }

    it "adds username and password from the store to URI for host" do
      Bundler.settings.temporary("credential_store" => "true") do
        expect(Bundler.settings["github.com"]).to be_nil
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", "https://u:p@github.com/ruby/rubygems.git", path.to_s], nil).and_return(["", "", clone_result])
        subject.checkout
      end
    end

    it "keeps original userinfo" do
      Bundler.settings.temporary("credential_store" => "true") do
        original = "https://orig:info@github.com/ruby/rubygems.git"
        git_proxy = described_class.new(Pathname("path"), original, options)
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", original, path.to_s], nil).and_return(["", "", clone_result])
        git_proxy.checkout
      end
    end
  end

  describe "filtering credentials out of command output" do
    let(:secret) { "s3cr3tp4ss" }
    let(:credentialed_uri) { "https://user:#{secret}@github.com/ruby/rubygems.git" }
    let(:redacted_uri) { "https://user@github.com/ruby/rubygems.git" }

    before do
      allow(Open3).to receive(:capture3).and_return(["", "fatal: repository '#{credentialed_uri}' not found", fail_result])
      allow(Open3).to receive(:capture3).with("git", "--version").and_return(["git version 2.14.0", "", clone_result])
    end

    it "redacts credentials configured for the host from failed commands" do
      Bundler.settings.temporary("github.com" => "user:#{secret}") do
        expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError) do |error|
          expect(error.message).not_to include(secret)
          expect(error.message).to include(redacted_uri)
        end
      end
    end

    it "redacts credentials configured for the full URI from failed commands" do
      Bundler.settings.temporary(uri => "user:#{secret}") do
        expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError) do |error|
          expect(error.message).not_to include(secret)
          expect(error.message).to include(redacted_uri)
        end
      end
    end

    it "redacts configured credentials from stdout and stderr" do
      Bundler.settings.temporary("github.com" => "user:#{secret}") do
        allow(Open3).to receive(:capture3).and_return(["cloning #{credentialed_uri}", "error: #{credentialed_uri}", fail_result])

        out, err, = git_proxy.send(:capture, ["fetch"], nil)

        expect(out).to eq("cloning #{redacted_uri}")
        expect(err).to eq("error: #{redacted_uri}")
      end
    end

    context "when the password contains characters that need shell escaping" do
      let(:secret) { "s3cr3t%21" }

      it "redacts configured credentials from failed commands and retries" do
        ui = record_ui do
          Bundler.settings.temporary("github.com" => "user:#{secret}") do
            expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError) do |error|
              expect(error.message).not_to include("s3cr3t")
              expect(error.command).to include(redacted_uri)
            end
          end
        end

        expect(ui.messages(:warn).any? {|m| m.start_with?("Retrying `git clone") }).to be(true)
        expect(ui.messages(:warn).join).not_to include("s3cr3t")
      end

      context "when the URI itself embeds credentials" do
        let(:uri) { credentialed_uri }

        it "redacts them from failed commands and retries" do
          ui = record_ui do
            expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError) do |error|
              expect(error.message).not_to include("s3cr3t")
              expect(error.command).to include(redacted_uri)
            end
          end

          expect(ui.messages(:warn).any? {|m| m.start_with?("Retrying `git clone") }).to be(true)
          expect(ui.messages(:warn).join).not_to include("s3cr3t")
        end
      end

      context "when the requested branch is missing" do
        let(:branch) { "main" }

        it "redacts them from the missing revision error" do
          allow(Open3).to receive(:capture3).and_return(["", "warning: Remote branch main not found in upstream origin", fail_result])
          allow(Open3).to receive(:capture3).with("git", "--version").and_return(["git version 2.49.0", "", clone_result])

          Bundler.settings.temporary("github.com" => "user:#{secret}") do
            expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::MissingGitRevisionError) do |error|
              expect(error.message).not_to include("s3cr3t")
              expect(error.message).to include(redacted_uri)
            end
          end
        end
      end
    end

    context "when the URI itself embeds credentials" do
      let(:uri) { credentialed_uri }

      it "redacts them from failed commands" do
        expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError) do |error|
          expect(error.message).not_to include(secret)
          expect(error.message).to include(redacted_uri)
        end
      end
    end

    describe "debug output of the commands run" do
      def debug_commands(&block)
        record_ui(&block).messages(:debug).grep(/\ARunning `git /)
      end

      it "reports each git command with configured credentials redacted" do
        commands = debug_commands do
          Bundler.settings.temporary("github.com" => "user:#{secret}") do
            expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError)
          end
        end

        expect(commands.any? {|c| c.include?("clone --bare") }).to be(true)
        expect(commands.join).not_to include(secret)
        expect(commands.join).to include(redacted_uri)
      end

      context "when the URI itself embeds credentials" do
        let(:uri) { credentialed_uri }

        it "redacts them" do
          commands = debug_commands do
            expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError)
          end

          expect(commands).not_to be_empty
          expect(commands.join).not_to include(secret)
          expect(commands.join).to include(redacted_uri)
        end
      end

      context "when the password contains characters that need shell escaping" do
        let(:secret) { "s3cr3t%21" }

        it "still redacts it" do
          commands = debug_commands do
            Bundler.settings.temporary("github.com" => "user:#{secret}") do
              expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::GitCommandError)
            end
          end

          expect(commands).not_to be_empty
          expect(commands.join).not_to include("s3cr3t")
        end
      end
    end

    context "when no credentials are involved" do
      it "leaves output untouched" do
        allow(Open3).to receive(:capture3).and_return(["cloning #{uri}", "error: #{uri}", fail_result])

        out, err, = git_proxy.send(:capture, ["fetch"], nil)

        expect(out).to eq("cloning #{uri}")
        expect(err).to eq("error: #{uri}")
      end
    end
  end

  describe "#copy_to" do
    let(:revision) { "abc123" }
    let(:destination) { tmp("git-proxy-copy") }

    before do
      # The bare cache (`path`) is the clone source, so stub it away and only
      # exercise the post-clone wiring of the working copy at `destination`.
      allow(File).to receive(:stat).and_call_original
      allow(File).to receive(:stat).with(destination).and_return(double("File::Stat", mode: 0o755))
      allow(File).to receive(:chmod)
      allow(git_proxy).to receive(:capture).and_return(["", "", clone_result])
    end

    it "points the working copy's origin back at the real remote" do
      expect(git_proxy).to receive(:capture).with(["remote", "set-url", "origin", uri], destination).and_return(["", "", clone_result])
      git_proxy.copy_to(destination)
    end

    it "does not persist credentials in the working copy's origin" do
      Bundler.settings.temporary(uri => "u:p") do
        credentialed_uri = "https://u:p@github.com/ruby/rubygems.git"
        expect(git_proxy).not_to receive(:capture).with(["remote", "set-url", "origin", credentialed_uri], destination)
        expect(git_proxy).to receive(:capture).with(["remote", "set-url", "origin", uri], destination).and_return(["", "", clone_result])
        git_proxy.copy_to(destination)
      end
    end

    context "with sparse_checkout option" do
      let(:options) { { "sparse_checkout" => ["packages/foo"] } }

      it "clones the working copy from the local cache" do
        expect(git_proxy).to receive(:capture).with(["clone", "--no-checkout", "--quiet", path.to_s, destination.to_s], nil).and_return(["", "", clone_result])
        expect(git_proxy).not_to receive(:capture).with(array_including("--filter=blob:none"), anything)
        git_proxy.copy_to(destination)
      end
    end

    context "when the remote URI embeds credentials" do
      let(:uri) { "https://user:secret@github.com/ruby/rubygems.git" }

      it "strips the password before writing origin" do
        filtered_uri = "https://user@github.com/ruby/rubygems.git"
        expect(git_proxy).not_to receive(:capture).with(["remote", "set-url", "origin", uri], destination)
        expect(git_proxy).to receive(:capture).with(["remote", "set-url", "origin", filtered_uri], destination).and_return(["", "", clone_result])
        git_proxy.copy_to(destination)
      end
    end
  end

  describe "#version" do
    context "with a normal version number" do
      before do
        expect(described_class).to receive(:full_version).
          and_return("git version 1.2.3")
      end

      it "returns the git version number" do
        expect(git_proxy.version).to eq("1.2.3")
      end

      it "does not raise an error when passed into Gem::Version.create" do
        expect { Gem::Version.create git_proxy.version }.not_to raise_error
      end
    end

    context "with a OSX version number" do
      before do
        expect(described_class).to receive(:full_version).
          and_return("git version 1.2.3 (Apple Git-BS)")
      end

      it "strips out OSX specific additions in the version string" do
        expect(git_proxy.version).to eq("1.2.3")
      end

      it "does not raise an error when passed into Gem::Version.create" do
        expect { Gem::Version.create git_proxy.version }.not_to raise_error
      end
    end

    context "with a msysgit version number" do
      before do
        expect(described_class).to receive(:full_version).
          and_return("git version 1.2.3.msysgit.0")
      end

      it "strips out msysgit specific additions in the version string" do
        expect(git_proxy.version).to eq("1.2.3")
      end

      it "does not raise an error when passed into Gem::Version.create" do
        expect { Gem::Version.create git_proxy.version }.not_to raise_error
      end
    end
  end

  describe "#full_version" do
    context "with a normal version number" do
      before do
        status = double("success?" => true)
        expect(Open3).to receive(:capture3).with("git", "--version").
          and_return(["git version 1.2.3", "", status])
      end

      it "returns the git version number" do
        expect(git_proxy.full_version).to eq("1.2.3")
      end
    end

    context "with a OSX version number" do
      before do
        status = double("success?" => true)
        expect(Open3).to receive(:capture3).with("git", "--version").
          and_return(["git version 1.2.3 (Apple Git-BS)", "", status])
      end

      it "does not strip out OSX specific additions in the version string" do
        expect(git_proxy.full_version).to eq("1.2.3 (Apple Git-BS)")
      end
    end

    context "with a msysgit version number" do
      before do
        status = double("success?" => true)
        expect(Open3).to receive(:capture3).with("git", "--version").
          and_return(["git version 1.2.3.msysgit.0", "", status])
      end

      it "does not strip out msysgit specific additions in the version string" do
        expect(git_proxy.full_version).to eq("1.2.3.msysgit.0")
      end
    end
  end

  it "doesn't allow arbitrary code execution through Gemfile uris with a leading dash" do
    gemfile <<~G
      gem "poc", git: "-u./pay:load.sh"
    G

    file = bundled_app("pay:load.sh")

    create_file file, <<~RUBY
      #!/bin/sh

      touch #{bundled_app("canary")}
    RUBY

    FileUtils.chmod("+x", file)

    bundle :lock, raise_on_error: false

    expect(Pathname.new(bundled_app("canary"))).not_to exist
  end

  context "URI is HTTP" do
    let(:uri) { "http://github.com/ruby/rubygems.git" }
    let(:clone_args_without_depth) { ["clone", "--bare", "--no-hardlinks", "--quiet", "--no-tags", "--single-branch"] }

    it "retries clone without --depth when dumb http transport fails" do
      allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
      expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", uri, path.to_s], nil).and_return(["", "dumb http transport does not support shallow capabilities", fail_result])
      expect(git_proxy).to receive(:capture).with([*clone_args_without_depth, "--", uri, path.to_s], nil).and_return(["", "", clone_result])

      subject.checkout
    end
  end

  describe "#installed_to?" do
    let(:destination) { "install/dir" }
    let(:destination_dir_exists) { true }
    let(:children) { ["gem.gemspec", "README.me", ".git", "Rakefile"] }

    before do
      allow(Dir).to receive(:exist?).with(destination).and_return(destination_dir_exists)
      allow(Dir).to receive(:children).with(destination).and_return(children)
    end

    context "when destination dir exists with children other than just .git" do
      it "returns true" do
        expect(git_proxy.installed_to?(destination)).to be true
      end
    end

    context "when destination dir does not exist" do
      let(:destination_dir_exists) { false }

      it "returns false" do
        expect(git_proxy.installed_to?(destination)).to be false
      end
    end

    context "when destination dir is empty" do
      let(:children) { [] }

      it "returns false" do
        expect(git_proxy.installed_to?(destination)).to be false
      end
    end

    context "when destination dir has only .git directory" do
      let(:children) { [".git"] }

      it "returns false" do
        expect(git_proxy.installed_to?(destination)).to be false
      end
    end
  end

  describe "#checkout" do
    context "when the repository isn't cloned" do
      before do
        allow(path).to receive(:exist?).and_return(false)
      end

      it "clones the repository" do
        allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
        expect(git_proxy).to receive(:capture).with([*base_clone_args, "--", uri, path.to_s], nil).and_return(["", "", clone_result])
        subject.checkout
      end
    end

    context "when the repository is cloned" do
      before do
        allow(path).to receive(:exist?).and_return(true)
      end

      context "with a locked revision" do
        let(:revision) { Digest::SHA1.hexdigest("ruby") }

        context "when the revision exists locally" do
          it "uses the cached revision" do
            allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
            expect(git_proxy).to receive(:git).with("cat-file", "-e", revision, dir: path).and_return(true)
            subject.checkout
          end
        end

        context "when the revision doesn't exist locally" do
          it "fetches the specific revision" do
            allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
            expect(git_proxy).to receive(:git).with("cat-file", "-e", revision, dir: path).and_raise(Bundler::GitError)
            expect(git_proxy).to receive(:capture).with(["fetch", "--force", "--quiet", "--no-tags", "--depth", "1", "--", uri, "#{revision}:refs/#{revision}-sha"], path).and_return(["", "", clone_result])
            subject.checkout
          end
        end
      end

      context "with no explicit ref" do
        it "fetches the HEAD revision" do
          parsed_revision = Digest::SHA1.hexdigest("ruby")
          allow(git_proxy).to receive(:git_local).with("rev-parse", "--abbrev-ref", "HEAD", dir: path).and_return(parsed_revision)
          allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
          expect(git_proxy).to receive(:capture).with(["fetch", "--force", "--quiet", "--no-tags", "--depth", "1", "--", uri, "refs/heads/#{parsed_revision}:refs/heads/#{parsed_revision}"], path).and_return(["", "", clone_result])
          subject.checkout
        end
      end

      context "with a commit ref" do
        let(:ref) { Digest::SHA1.hexdigest("ruby") }

        context "when the revision exists locally" do
          it "uses the cached revision" do
            allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
            expect(git_proxy).to receive(:git).with("cat-file", "-e", ref, dir: path).and_return(true)
            subject.checkout
          end
        end

        context "when the revision doesn't exist locally" do
          it "fetches the specific revision" do
            allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
            expect(git_proxy).to receive(:git).with("cat-file", "-e", ref, dir: path).and_raise(Bundler::GitError)
            expect(git_proxy).to receive(:capture).with(["fetch", "--force", "--quiet", "--no-tags", "--depth", "1", "--", uri, "#{ref}:refs/#{ref}-sha"], path).and_return(["", "", clone_result])
            subject.checkout
          end
        end
      end

      context "with a non-commit ref" do
        let(:ref) { "HEAD" }

        it "fetches all revisions" do
          allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
          expect(git_proxy).to receive(:capture).with(["fetch", "--force", "--quiet", "--no-tags", "--", uri, "refs/*:refs/*"], path).and_return(["", "", clone_result])
          subject.checkout
        end
      end

      context "when the remote no longer has the branch HEAD points at" do
        let(:cached_branch) { "main" }
        let(:missing_ref) { ["", "fatal: couldn't find remote ref refs/heads/#{cached_branch}", fail_result] }
        let(:symref_advertisement) { ["ref: refs/heads/renamed\tHEAD\n", "", clone_result] }

        before do
          allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
          allow(git_proxy).to receive(:git_local).with("rev-parse", "--abbrev-ref", "HEAD", dir: path).and_return(cached_branch)
          allow(git_proxy).to receive(:capture).with([*base_fetch_args, "--", uri, "refs/heads/#{cached_branch}:refs/heads/#{cached_branch}"], path).and_return(missing_ref)
        end

        it "follows the branch the remote now points HEAD at" do
          expect(git_proxy).to receive(:capture).with(["ls-remote", "--symref", "--", uri, "HEAD"], path).and_return(symref_advertisement)
          expect(git_proxy).to receive(:capture).with([*base_fetch_args, "--", uri, "refs/heads/renamed:refs/heads/renamed"], path).and_return(["", "", clone_result])
          expect(git_proxy).to receive(:git).with("symbolic-ref", "HEAD", "refs/heads/renamed", dir: path)
          subject.checkout
        end

        context "and a revision is locked" do
          let(:revision) { Digest::SHA1.hexdigest("ruby") }

          it "does not ask the remote for its default branch" do
            expect(git_proxy).to receive(:git).with("cat-file", "-e", revision, dir: path).and_raise(Bundler::GitError)
            expect(git_proxy).to receive(:capture).with([*base_fetch_args, "--", uri, "#{revision}:refs/#{revision}-sha"], path).and_return(missing_ref)
            expect(git_proxy).not_to receive(:capture).with(["ls-remote", "--symref", "--", uri, "HEAD"], path)
            expect { subject.checkout }.to raise_error(Bundler::Source::Git::MissingGitRevisionError)
          end
        end
      end

      context "URI is HTTP" do
        let(:uri) { "http://github.com/ruby/rubygems.git" }

        it "retries fetch without --depth when dumb http transport fails" do
          parsed_revision = Digest::SHA1.hexdigest("ruby")
          allow(git_proxy).to receive(:git_local).with("rev-parse", "--abbrev-ref", "HEAD", dir: path).and_return(parsed_revision)
          allow(git_proxy).to receive(:git_local).with("--version").and_return("git version 2.14.0")
          expect(git_proxy).to receive(:capture).with([*base_fetch_args, "--", uri, "refs/heads/#{parsed_revision}:refs/heads/#{parsed_revision}"], path).and_return(["", "dumb http transport does not support shallow capabilities", fail_result])
          expect(git_proxy).to receive(:capture).with(["fetch", "--force", "--quiet", "--no-tags", "--", uri, "refs/heads/#{parsed_revision}:refs/heads/#{parsed_revision}"], path).and_return(["", "", clone_result])
          subject.checkout
        end
      end
    end
  end

  describe "#supports_sparse_checkout?" do
    it "returns true for git 2.25+" do
      allow(described_class).to receive(:full_version).and_return("2.25.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be true
    end

    it "returns true for git 2.30+" do
      allow(described_class).to receive(:full_version).and_return("2.30.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be true
    end

    it "returns false for git < 2.25" do
      allow(described_class).to receive(:full_version).and_return("2.24.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be false
    end

    it "returns false for git 2.20" do
      allow(described_class).to receive(:full_version).and_return("2.20.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be false
    end
  end

  describe "#setup_sparse_checkout" do
    let(:destination) { Pathname("destination") }

    context "with sparse_checkout option" do
      let(:options) { { "sparse_checkout" => ["packages/foo"] } }

      context "with git 2.35+" do
        it "runs sparse-checkout set with cone mode" do
          allow(described_class).to receive(:full_version).and_return("2.35.0")
          expect(git_proxy).to receive(:git).with("sparse-checkout", "set", "--cone", "packages/foo", dir: destination)
          git_proxy.send(:setup_sparse_checkout, destination)
        end
      end

      context "with git 2.25 through 2.34" do
        it "initializes cone mode before setting the directory" do
          allow(described_class).to receive(:full_version).and_return("2.34.1")
          expect(git_proxy).to receive(:git).with("sparse-checkout", "init", "--cone", dir: destination).ordered
          expect(git_proxy).to receive(:git).with("sparse-checkout", "set", "packages/foo", dir: destination).ordered
          git_proxy.send(:setup_sparse_checkout, destination)
        end
      end

      context "with git < 2.25" do
        it "skips sparse checkout and warns" do
          allow(described_class).to receive(:full_version).and_return("2.20.0")
          expect(git_proxy).not_to receive(:git).with("sparse-checkout", any_args)
          ui = record_ui { git_proxy.send(:setup_sparse_checkout, destination) }
          expect(ui.calls(:warn).map(&:size)).to eq([1])
          expect(ui.calls(:warn)[0][0]).to match(/doesn't support sparse-checkout/)
        end
      end
    end

    context "without sparse_checkout option" do
      let(:options) { {} }

      it "does nothing" do
        expect(git_proxy).not_to receive(:git)
        git_proxy.send(:setup_sparse_checkout, destination)
      end
    end
  end

  context "with sparse_checkout option" do
    let(:options) { { "sparse_checkout" => ["packages/foo"] } }

    it "stores sparse_checkout from options" do
      expect(git_proxy.sparse_checkout).to eq(["packages/foo"])
    end
  end
end
