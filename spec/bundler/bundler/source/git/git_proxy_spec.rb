# frozen_string_literal: true

require "rubygems/credential_store"
require "shellwords"
require "socket"
require_relative "../../../support/fake_credential_backend"

RSpec.describe Bundler::Source::Git::GitProxy do
  let(:path) { tmp("git_cache/rubygems") }
  let(:uri) { "https://github.com/ruby/rubygems.git" }
  let(:ref) { nil }
  let(:branch) { nil }
  let(:tag) { nil }
  let(:options) { { "ref" => ref, "branch" => branch, "tag" => tag }.compact }
  let(:revision) { nil }
  let(:git_source) { nil }
  let(:remote) { build_git("foo") }
  let(:base_clone_args) { ["clone", "--bare", "--no-hardlinks", "--quiet", "--no-tags", "--depth", "1", "--single-branch"] }
  let(:base_fetch_args) { ["fetch", "--force", "--quiet", "--no-tags", "--depth", "1"] }
  subject(:git_proxy) { described_class.new(path, uri, options, revision, git_source) }

  # Makes git find +repository+ at +url+. Every other HTTPS URL leads to a missing
  # directory, so a wrong one fails without using the network.
  def redirect_url(url, repository)
    git "config --global url.#{file_uri_for(tmp("missing"))}/.insteadOf https://"
    git "config --global url.#{file_uri_for(repository)}.insteadOf #{url}"
  end

  # The arguments of each git command that ran, without the options that every
  # command gets.
  def git_commands(ui)
    ui.messages(:debug).grep(/\ARunning `git /).map do |message|
      args = message.delete_prefix("Running `").delete_suffix("`").shellsplit
      args.drop(args.index("maintenance.auto=false") + 1)
    end
  end

  # Makes GitProxy see this version of git. It keeps the version, so the commands
  # after this still run the real git.
  def simulate_git_version(version)
    fake_git = tmp("fake_git")
    fake_git.mkpath
    if Gem.win_platform?
      fake_git.join("git.bat").write("@echo git version #{version}\n")
    else
      fake_git.join("git").write("#!/bin/sh\necho 'git version #{version}'\n")
      fake_git.join("git").chmod(0o755)
    end
    with_path_added(fake_git) { described_class.full_version }
  end

  # Serves +repository+ as static files, which git calls the dumb HTTP transport.
  def serve_dumb_http(repository)
    git "update-server-info", repository
    ENV["no_proxy"] = "127.0.0.1"
    server = TCPServer.new("127.0.0.1", 0)
    thread = Thread.new do
      loop do
        client = server.accept
        file = repository.join(client.gets[%r{\AGET /([^ ?]*)}, 1])
        nil until client.gets.to_s.chomp.empty?
        status, body = file.file? ? ["200 OK", file.binread] : ["404 Not Found", ""]
        client.write "HTTP/1.1 #{status}\r\nContent-Length: #{body.bytesize}\r\nConnection: close\r\n\r\n", body
        client.close
      end
    end
    yield "http://127.0.0.1:#{server.addr[1]}/.git"
  ensure
    thread&.kill
    thread&.join
    server&.close
  end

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
      redirect_url("https://u:p@github.com/ruby/rubygems.git", remote.path)

      Bundler.settings.temporary(uri => "u:p") do
        git_proxy.checkout
      end

      expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
    end

    it "adds username and password to URI for host" do
      redirect_url("https://u:p@github.com/ruby/rubygems.git", remote.path)

      Bundler.settings.temporary("github.com" => "u:p") do
        git_proxy.checkout
      end

      expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
    end

    it "does not add username and password to mismatched URI" do
      redirect_url(uri, remote.path)

      Bundler.settings.temporary("https://u:p@github.com/ruby/rubygems-mismatch.git" => "u:p") do
        git_proxy.checkout
      end

      expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
    end

    it "keeps original userinfo" do
      original = "https://orig:info@github.com/ruby/rubygems.git"
      redirect_url(original, remote.path)
      git_proxy = described_class.new(path, original, options)

      Bundler.settings.temporary("github.com" => "u:p") do
        git_proxy.checkout
      end

      expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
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
      redirect_url("https://u:p@github.com/ruby/rubygems.git", remote.path)

      Bundler.settings.temporary("credential_store" => "true") do
        expect(Bundler.settings["github.com"]).to be_nil
        git_proxy.checkout
      end

      expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
    end

    it "keeps original userinfo" do
      original = "https://orig:info@github.com/ruby/rubygems.git"
      redirect_url(original, remote.path)
      git_proxy = described_class.new(path, original, options)

      Bundler.settings.temporary("credential_store" => "true") do
        git_proxy.checkout
      end

      expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
    end
  end

  describe "filtering credentials out of command output" do
    let(:secret) { "s3cr3tp4ss" }
    let(:credentialed_uri) { "https://user:#{secret}@github.com/ruby/rubygems.git" }
    let(:redacted_uri) { "https://user@github.com/ruby/rubygems.git" }
    let(:repository) { tmp("missing/rubygems") }

    before do
      redirect_url(credentialed_uri, repository)
      # Makes git print its arguments to stderr, including the password.
      ENV["GIT_TRACE"] = "1"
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
        out, err, = git_proxy.send(:capture, ["rev-parse", "--sq-quote", credentialed_uri], nil)

        expect(out).to eq(" '#{redacted_uri}'\n")
        expect(err).to include(redacted_uri)
        expect(err).not_to include(secret)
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
        let(:branch) { "missing" }
        let(:repository) { remote.path }

        it "redacts them from the missing revision error" do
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
        out, err, = git_proxy.send(:capture, ["rev-parse", "--sq-quote", uri], nil)

        expect(out).to eq(" '#{uri}'\n")
        expect(err).to include(uri)
      end
    end
  end

  describe "#copy_to" do
    let(:remote) { build_git("foo") {|s| s.write "packages/foo/foo.rb" } }
    let(:revision) { remote.ref_for("HEAD") }
    let(:destination) { tmp("git-proxy-copy") }

    # Not `git remote get-url`, which applies the redirect.
    def origin_url
      git("config remote.origin.url", destination).strip
    end

    before do
      redirect_url(uri, remote.path)
      git_proxy.checkout
    end

    it "points the working copy's origin back at the real remote" do
      git_proxy.copy_to(destination)

      expect(origin_url).to eq(uri)
      expect(git("rev-parse HEAD", destination).strip).to eq(revision)
      expect(destination.join("lib/foo.rb")).to exist
    end

    it "does not persist credentials in the working copy's origin" do
      git_proxy = described_class.new(path, uri, options, revision)

      Bundler.settings.temporary(uri => "u:p") do
        git_proxy.copy_to(destination)
      end

      expect(origin_url).to eq(uri)
    end

    context "with sparse_checkout option" do
      let(:options) { { "sparse_checkout" => ["packages/foo"] } }

      it "clones the working copy from the local cache" do
        ui = record_ui { git_proxy.copy_to(destination) }

        clones = git_commands(ui).select {|command| command.first == "clone" }
        expect(clones).to eq([["clone", "--no-checkout", "--quiet", path.to_s, destination.to_s]])
        expect(destination.join("packages/foo/foo.rb")).to exist
        expect(destination.join("lib")).not_to exist
      end
    end

    context "when the remote URI embeds credentials" do
      let(:uri) { "https://user:secret@github.com/ruby/rubygems.git" }

      it "strips the password before writing origin" do
        git_proxy.copy_to(destination)

        expect(origin_url).to eq("https://user@github.com/ruby/rubygems.git")
      end
    end
  end

  describe "#version" do
    context "with a normal version number" do
      before { simulate_git_version("1.2.3") }

      it "returns the git version number" do
        expect(git_proxy.version).to eq("1.2.3")
      end

      it "does not raise an error when passed into Gem::Version.create" do
        expect { Gem::Version.create git_proxy.version }.not_to raise_error
      end
    end

    context "with a OSX version number" do
      before { simulate_git_version("1.2.3 (Apple Git-BS)") }

      it "strips out OSX specific additions in the version string" do
        expect(git_proxy.version).to eq("1.2.3")
      end

      it "does not raise an error when passed into Gem::Version.create" do
        expect { Gem::Version.create git_proxy.version }.not_to raise_error
      end
    end

    context "with a msysgit version number" do
      before { simulate_git_version("1.2.3.msysgit.0") }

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
      before { simulate_git_version("1.2.3") }

      it "returns the git version number" do
        expect(git_proxy.full_version).to eq("1.2.3")
      end
    end

    context "with a OSX version number" do
      before { simulate_git_version("1.2.3 (Apple Git-BS)") }

      it "does not strip out OSX specific additions in the version string" do
        expect(git_proxy.full_version).to eq("1.2.3 (Apple Git-BS)")
      end
    end

    context "with a msysgit version number" do
      before { simulate_git_version("1.2.3.msysgit.0") }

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
    let(:clone_args_without_depth) { ["clone", "--bare", "--no-hardlinks", "--quiet", "--no-tags", "--single-branch"] }

    it "retries clone without --depth when dumb http transport fails" do
      serve_dumb_http(remote.path) do |uri|
        git_proxy = described_class.new(path, uri, options)
        ui = record_ui { git_proxy.checkout }

        expect(git_commands(ui)).to eq([
          [*base_clone_args, "--", uri, path.to_s],
          [*clone_args_without_depth, "--", uri, path.to_s],
        ])
        expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
      end
    end
  end

  describe "#installed_to?" do
    let(:destination) { tmp("install/dir") }
    let(:children) { ["gem.gemspec", "README.me", ".git", "Rakefile"] }

    before do
      children.each {|child| create_file destination.join(child) }
    end

    context "when destination dir exists with children other than just .git" do
      it "returns true" do
        expect(git_proxy.installed_to?(destination)).to be true
      end
    end

    context "when destination dir does not exist" do
      let(:children) { [] }

      it "returns false" do
        expect(git_proxy.installed_to?(destination)).to be false
      end
    end

    context "when destination dir is empty" do
      let(:children) { [] }

      before { destination.mkpath }

      it "returns false" do
        expect(git_proxy.installed_to?(destination)).to be false
      end
    end

    context "when destination dir has only .git directory" do
      let(:children) { [".git/HEAD"] }

      it "returns false" do
        expect(git_proxy.installed_to?(destination)).to be false
      end
    end
  end

  describe "#checkout" do
    before { redirect_url(uri, remote.path) }

    context "when the repository isn't cloned" do
      it "clones the repository" do
        ui = record_ui { git_proxy.checkout }

        expect(git_commands(ui)).to eq([[*base_clone_args, "--", uri, path.to_s]])
        expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
      end
    end

    context "when the repository is cloned" do
      # A clone made by Bundler itself is shallow, and moving that one to another
      # revision fetches with --unshallow.
      before { git "clone --bare #{file_uri_for(remote.path)} #{path}", tmp }

      context "with a locked revision" do
        let(:revision) { remote.ref_for("HEAD") }

        context "when the revision exists locally" do
          it "uses the cached revision" do
            ui = record_ui { git_proxy.checkout }

            expect(git_commands(ui)).to eq([["cat-file", "-e", revision]])
          end
        end

        context "when the revision doesn't exist locally" do
          before { update_git "foo" }

          it "fetches the specific revision" do
            ui = record_ui { git_proxy.checkout }

            expect(git_commands(ui)).to eq([
              ["cat-file", "-e", revision],
              [*base_fetch_args, "--", uri, "#{revision}:refs/#{revision}-sha"],
            ])
            expect(git("rev-parse refs/#{revision}-sha", path).strip).to eq(revision)
          end
        end
      end

      context "with no explicit ref" do
        before { update_git "foo" }

        it "fetches the HEAD revision" do
          ui = record_ui { git_proxy.checkout }

          expect(git_commands(ui)).to eq([
            ["rev-parse", "--abbrev-ref", "HEAD"],
            [*base_fetch_args, "--", uri, "refs/heads/main:refs/heads/main"],
          ])
          expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
        end
      end

      context "with a commit ref" do
        let(:ref) { remote.ref_for("HEAD") }

        context "when the revision exists locally" do
          it "uses the cached revision" do
            ui = record_ui { git_proxy.checkout }

            expect(git_commands(ui)).to eq([["cat-file", "-e", ref]])
          end
        end

        context "when the revision doesn't exist locally" do
          before { update_git "foo" }

          it "fetches the specific revision" do
            ui = record_ui { git_proxy.checkout }

            expect(git_commands(ui)).to eq([
              ["cat-file", "-e", ref],
              [*base_fetch_args, "--", uri, "#{ref}:refs/#{ref}-sha"],
            ])
            expect(git("rev-parse refs/#{ref}-sha", path).strip).to eq(ref)
          end
        end
      end

      context "with a non-commit ref" do
        let(:ref) { "HEAD" }

        before { update_git "foo", tag: "v1.0" }

        it "fetches all revisions" do
          ui = record_ui { git_proxy.checkout }

          expect(git_commands(ui)).to eq([["fetch", "--force", "--quiet", "--no-tags", "--", uri, "refs/*:refs/*"]])
          expect(git("rev-parse main v1.0", path)).to eq(git("rev-parse main v1.0", remote.path))
        end
      end

      context "when the remote no longer has the branch HEAD points at" do
        before do
          update_git "foo"
          git "branch -m main renamed", remote.path
        end

        it "follows the branch the remote now points HEAD at" do
          ui = record_ui { git_proxy.checkout }

          expect(git_commands(ui)).to include(["ls-remote", "--symref", "--", uri, "HEAD"])
          expect(git_commands(ui)).to include([*base_fetch_args, "--", uri, "refs/heads/renamed:refs/heads/renamed"])
          expect(git("symbolic-ref HEAD", path).strip).to eq("refs/heads/renamed")
          expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
        end

        context "and a revision is locked" do
          let(:revision) { Digest::SHA1.hexdigest("ruby") }

          it "does not ask the remote for its default branch" do
            ui = record_ui do
              expect { git_proxy.checkout }.to raise_error(Bundler::Source::Git::MissingGitRevisionError)
            end

            expect(git_commands(ui)).to eq([
              ["cat-file", "-e", revision],
              [*base_fetch_args, "--", uri, "#{revision}:refs/#{revision}-sha"],
            ])
          end
        end
      end

      context "URI is HTTP" do
        before { update_git "foo" }

        it "retries fetch without --depth when dumb http transport fails" do
          serve_dumb_http(remote.path) do |uri|
            git_proxy = described_class.new(path, uri, options)
            ui = record_ui { git_proxy.checkout }

            expect(git_commands(ui)).to eq([
              ["rev-parse", "--abbrev-ref", "HEAD"],
              [*base_fetch_args, "--", uri, "refs/heads/main:refs/heads/main"],
              ["fetch", "--force", "--quiet", "--no-tags", "--", uri, "refs/heads/main:refs/heads/main"],
            ])
            expect(git_proxy.revision).to eq(remote.ref_for("HEAD"))
          end
        end
      end
    end
  end

  describe "#supports_sparse_checkout?" do
    it "returns true for git 2.25+" do
      simulate_git_version("2.25.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be true
    end

    it "returns true for git 2.30+" do
      simulate_git_version("2.30.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be true
    end

    it "returns false for git < 2.25" do
      simulate_git_version("2.24.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be false
    end

    it "returns false for git 2.20" do
      simulate_git_version("2.20.0")
      expect(git_proxy.send(:supports_sparse_checkout?)).to be false
    end
  end

  describe "#setup_sparse_checkout" do
    let(:remote) { build_git("foo") {|s| s.write "packages/foo/foo.rb" } }
    let(:destination) { remote.path }

    context "with sparse_checkout option" do
      let(:options) { { "sparse_checkout" => ["packages/foo"] } }

      context "with git 2.35+" do
        it "runs sparse-checkout set with cone mode" do
          simulate_git_version("2.35.0")
          ui = record_ui { git_proxy.send(:setup_sparse_checkout, destination) }

          expect(git_commands(ui)).to eq([["sparse-checkout", "set", "--cone", "packages/foo"]])
          expect(destination.join("packages/foo/foo.rb")).to exist
          expect(destination.join("lib")).not_to exist
        end
      end

      context "with git 2.25 through 2.34" do
        it "initializes cone mode before setting the directory" do
          simulate_git_version("2.34.1")
          ui = record_ui { git_proxy.send(:setup_sparse_checkout, destination) }

          expect(git_commands(ui)).to eq([
            ["sparse-checkout", "init", "--cone"],
            ["sparse-checkout", "set", "packages/foo"],
          ])
          expect(destination.join("packages/foo/foo.rb")).to exist
          expect(destination.join("lib")).not_to exist
        end
      end

      context "with git < 2.25" do
        it "skips sparse checkout and warns" do
          simulate_git_version("2.20.0")
          ui = record_ui { git_proxy.send(:setup_sparse_checkout, destination) }
          expect(ui.calls(:warn).map(&:size)).to eq([1])
          expect(ui.calls(:warn)[0][0]).to match(/doesn't support sparse-checkout/)
          expect(git_commands(ui)).to eq([])
        end
      end
    end

    context "without sparse_checkout option" do
      let(:options) { {} }

      it "does nothing" do
        ui = record_ui { git_proxy.send(:setup_sparse_checkout, destination) }
        expect(git_commands(ui)).to eq([])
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
