# frozen_string_literal: true

Bundler::TestCase.describe "bundle clean" do
  def should_have_gems(*gems)
    gems.each do |g|
      expect(vendored_gems("gems/#{g}")).to exist
      expect(vendored_gems("specifications/#{g}.gemspec")).to exist
      expect(vendored_gems("cache/#{g}.gem")).to exist
    end
  end

  def should_not_have_gems(*gems)
    gems.each do |g|
      expect(vendored_gems("gems/#{g}")).not_to exist
      expect(vendored_gems("specifications/#{g}.gemspec")).not_to exist
      expect(vendored_gems("cache/#{g}.gem")).not_to exist
    end
  end

  it "removes unused gems that are different" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
    G
    bundle "install"

    bundle :clean

    expect(out).to include("Removing foo (1.0)")

    should_have_gems "thin-1.0", "myrack-1.0.0"
    should_not_have_gems "foo-1.0"

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "removes what it can and reports every unused gem directory it cannot remove", :permissions do
    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
      gem "myrack"
      gem "thin"
      gem "weakling"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G
    bundle "install"

    stale_gem_paths = [vendored_gems("gems/foo-1.0"), vendored_gems("gems/weakling-0.0.3")]
    FileUtils.chmod(0o500, stale_gem_paths)

    bundle :clean, raise_on_error: false

    expect(exitstatus).to eq(44)
    expect(err).to include(stale_gem_paths[0].to_s).and include(stale_gem_paths[1].to_s)
    expect(err).to include("grant write permissions")
    expect(out).to include("Removing thin (1.0)")
    expect(out).not_to include("Removing foo")
    expect(out).not_to include("Removing weakling")
    should_not_have_gems "thin-1.0"
    expect(stale_gem_paths).to all(exist)
  ensure
    FileUtils.chmod(0o755, stale_gem_paths.select(&:exist?)) if stale_gem_paths
  end

  it "treats an unused gem directory that disappears before removal as removed" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
      gem "myrack"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G
    bundle "install"

    # Deletes foo-1.0 right before Bundler does, as another process cleaning
    # the same bundle would after Bundler listed its contents.
    remove_first = tmp("remove_foo_first.rb")
    File.write(remove_first, <<~'RUBY')
      TracePoint.new(:class) do |tp|
        next unless tp.self.name == "Bundler::FileUtils"

        tp.disable
        tp.self.singleton_class.prepend(Module.new do
          def rm_r(list, **options)
            Array(list).each do |path|
              next unless File.basename(path) == "foo-1.0"

              remove_entry(path)
              warn "Removed #{path} first"
            end
            super
          end
        end)
      end.enable
    RUBY

    bundle :clean, requires: [remove_first]

    expect(err).to include("Removed #{vendored_gems("gems/foo-1.0")} first")
    expect(out).to include("Removing foo (1.0)")
    should_not_have_gems "foo-1.0"
  end

  it "removes unused gems when the bundle path contains glob metacharacters" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/dir[1]"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
    G
    bundle "install"

    bundle :clean

    expect(out).to include("Removing foo (1.0)")

    metachar_vendored_gems = scoped_gem_path(bundled_app("vendor/dir[1]"))
    expect(metachar_vendored_gems.join("gems/foo-1.0")).not_to exist
    expect(metachar_vendored_gems.join("gems/thin-1.0")).to exist
  end

  it "removes old version of gem if unused" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "0.9.1"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      gem "foo"
    G
    bundle "install"

    bundle :clean

    expect(out).to include("Removing myrack (0.9.1)")

    should_have_gems "foo-1.0", "myrack-1.0.0"
    should_not_have_gems "myrack-0.9.1"

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "removes new version of gem if unused" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "0.9.1"
      gem "foo"
    G
    bundle "update myrack"

    bundle :clean

    expect(out).to include("Removing myrack (1.0.0)")

    should_have_gems "foo-1.0", "myrack-0.9.1"
    should_not_have_gems "myrack-1.0.0"

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "removes gems in bundle without groups" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"

      group :test_group do
        gem "myrack", "1.0.0"
      end
    G

    bundle_config "path vendor/bundle"
    bundle "install"
    bundle_config "without test_group"
    bundle "install"
    bundle :clean

    expect(out).to include("Removing myrack (1.0.0)")

    should_have_gems "foo-1.0"
    should_not_have_gems "myrack-1.0.0"

    expect(vendored_gems("bin/myrackup")).to_not exist
  end

  it "does not remove cached git dir if it's being used" do
    build_git "foo"
    revision = revision_for(lib_path("foo-1.0"))
    git_path = lib_path("foo-1.0")

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      git "#{git_path}", :ref => "#{revision}" do
        gem "foo"
      end
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    bundle :clean

    digest = Digest(:SHA1).hexdigest(git_path.to_s)
    cache_path = vendored_gems("cache/bundler/git/foo-1.0-#{digest}")
    expect(cache_path).to exist
  end

  it "removes unused git gems" do
    build_git "foo", path: lib_path("foo")
    git_path = lib_path("foo")
    revision = revision_for(git_path)

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      git "#{git_path}", :ref => "#{revision}" do
        gem "foo"
      end
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
    G
    bundle "install"

    bundle :clean

    expect(out).to include("Removing foo (#{revision[0..11]})")

    expect(vendored_gems("gems/myrack-1.0.0")).to exist
    expect(vendored_gems("bundler/gems/foo-#{revision[0..11]}")).not_to exist
    digest = Digest(:SHA1).hexdigest(git_path.to_s)
    expect(vendored_gems("cache/bundler/git/foo-#{digest}")).not_to exist

    expect(vendored_gems("specifications/myrack-1.0.0.gemspec")).to exist

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "reports an unused git cache directory it cannot remove", :permissions do
    build_git "foo", path: lib_path("foo")
    git_path = lib_path("foo")
    revision = revision_for(git_path)

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      git "#{git_path}", :ref => "#{revision}" do
        gem "foo"
      end
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
    G
    bundle "install"

    git_cache_path = vendored_gems("cache/bundler/git/foo-#{Digest(:SHA1).hexdigest(git_path.to_s)}")
    FileUtils.chmod(0o500, git_cache_path)

    bundle :clean, raise_on_error: false

    expect(exitstatus).to eq(44)
    expect(err).to include(git_cache_path.to_s)
    expect(out).to include("Removing foo (#{revision[0..11]})")
    expect(vendored_gems("bundler/gems/foo-#{revision[0..11]}")).not_to exist
    expect(git_cache_path).to exist
  ensure
    FileUtils.chmod(0o755, git_cache_path) if git_cache_path&.exist?
  end

  it "keeps used git gems even if installed to a symlinked location" do
    build_git "foo", path: lib_path("foo")
    git_path = lib_path("foo")
    revision = revision_for(git_path)

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      git "#{git_path}", :ref => "#{revision}" do
        gem "foo"
      end
    G

    FileUtils.mkdir_p(bundled_app("real-path"))
    File.symlink(bundled_app("real-path"), bundled_app("symlink-path"))

    bundle_config "path #{bundled_app("symlink-path")}"
    bundle "install"

    bundle :clean

    expect(out).not_to include("Removing foo (#{revision[0..11]})")

    expect(bundled_app("symlink-path/#{Bundler.ruby_scope}/bundler/gems/foo-#{revision[0..11]}")).to exist
  end

  it "removes old git gems on bundle update" do
    build_git "foo-bar", path: lib_path("foo-bar")
    revision = revision_for(lib_path("foo-bar"))

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      git "#{lib_path("foo-bar")}" do
        gem "foo-bar"
      end
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    update_git "foo-bar", path: lib_path("foo-bar")
    revision2 = revision_for(lib_path("foo-bar"))

    bundle "update", all: true
    bundle :clean

    expect(out).to include("Removing foo-bar (#{revision[0..11]})")

    expect(vendored_gems("gems/myrack-1.0.0")).to exist
    expect(vendored_gems("bundler/gems/foo-bar-#{revision[0..11]}")).not_to exist
    expect(vendored_gems("bundler/gems/foo-bar-#{revision2[0..11]}")).to exist

    expect(vendored_gems("specifications/myrack-1.0.0.gemspec")).to exist

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "does not remove nested gems in a git repo" do
    build_lib "activesupport", "3.0", path: lib_path("rails/activesupport")
    build_git "rails", "3.0", path: lib_path("rails") do |s|
      s.add_dependency "activesupport", "= 3.0"
    end
    revision = revision_for(lib_path("rails"))

    gemfile <<-G
      source "https://gem.repo1"
      gem "activesupport", :git => "#{lib_path("rails")}", :ref => '#{revision}'
    G

    bundle_config "path vendor/bundle"
    bundle "install"
    bundle :clean
    expect(out).to include("")

    expect(vendored_gems("bundler/gems/rails-#{revision[0..11]}")).to exist
  end

  it "does not remove git sources that are in without groups" do
    build_git "foo", path: lib_path("foo")
    git_path = lib_path("foo")
    revision = revision_for(git_path)

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
      group :test do
        git "#{git_path}", :ref => "#{revision}" do
          gem "foo"
        end
      end
    G
    bundle_config "path vendor/bundle"
    bundle_config "without test"
    bundle "install"

    bundle :clean

    expect(out).to include("")
    expect(vendored_gems("bundler/gems/foo-#{revision[0..11]}")).to exist
    digest = Digest(:SHA1).hexdigest(git_path.to_s)
    expect(vendored_gems("cache/bundler/git/foo-#{digest}")).to_not exist
  end

  it "does not blow up when using without groups" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"

      group :development do
        gem "foo"
      end
    G

    bundle_config "path vendor/bundle"
    bundle_config "without development"
    bundle "install"

    bundle :clean
  end

  it "displays an error when used without --path" do
    bundle_config "path.system true"
    install_gemfile <<-G
      source "https://gem.repo1"

      gem "myrack", "1.0.0"
    G

    bundle :clean, raise_on_error: false

    expect(exitstatus).to eq(15)
    expect(err).to include("--force")
  end

  # handling bundle clean upgrade path from the pre's
  it "removes .gem/.gemspec file even if there's no corresponding gem dir" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
    G
    bundle "install"

    FileUtils.rm(vendored_gems("bin/myrackup"))
    FileUtils.rm_r(vendored_gems("gems/thin-1.0"))
    FileUtils.rm_r(vendored_gems("gems/myrack-1.0.0"))

    bundle :clean

    should_not_have_gems "thin-1.0", "myrack-1.0"
    should_have_gems "foo-1.0"

    expect(vendored_gems("bin/myrackup")).not_to exist
  end

  it "removes orphaned gemspecs from ABI-scoped specification dirs", rubygems: ">= 4.1.0.a" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    abi_dir = vendored_gems("specifications/#{Gem.ruby_abi}")
    FileUtils.mkdir_p(abi_dir)
    orphaned_gemspec = File.join(abi_dir, "orphaned-1.0-deadbeef.gemspec")
    File.write(orphaned_gemspec, "orphaned")

    bundle :clean

    expect(File.exist?(orphaned_gemspec)).to be false
    should_have_gems "foo-1.0"
  end

  it "does not remove gemspecs for content-addressed gems in the bundle", :compact_index, rubygems: ">= 4.1.0.a" do
    skip "Gem::ContentAddress not available" if ruby_core?
    skip "A prerelease Ruby does not satisfy the ~> X.Y.0 ABI pin of content-addressed gems" if Gem.ruby_version.prerelease?

    simulate_platform "x86_64-linux" do
      current_abi = "#{Gem.ruby_version.segments[0]}.#{Gem.ruby_version.segments[1]}"
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      bundle_config "path vendor/bundle"
      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      bundle :clean

      abi_gemspecs = Dir.glob(vendored_gems("specifications/#{Gem.ruby_abi}/*.gemspec").to_s)
      expect(abi_gemspecs.size).to eq(1), "expected content-addressed gemspec to be preserved, found: #{abi_gemspecs}"
    end
  end

  it "does not call clean automatically when using system gems" do
    bundle_config "path.system true"

    install_gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "myrack"
    G

    install_gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G

    installed_gems_list
    expect(out).to include("myrack (1.0.0)").and include("thin (1.0)")
  end

  it "does not clean on bundle update when path has not been set" do
    build_repo2

    install_gemfile <<-G
      source "https://gem.repo2"

      gem "foo"
    G

    update_repo2 do
      build_gem "foo", "1.0.1"
    end

    bundle "update", all: true

    files = Pathname.glob(default_bundle_path("*", "*"))
    files.map! {|f| f.to_s.sub(default_bundle_path.to_s, "") }
    expected_files = %W[
      /bin/bundle
      /bin/bundler
      /cache/bundler-#{Bundler::VERSION}.gem
      /cache/foo-1.0.1.gem
      /cache/foo-1.0.gem
      /gems/bundler-#{Bundler::VERSION}
      /gems/foo-1.0
      /gems/foo-1.0.1
      /specifications/bundler-#{Bundler::VERSION}.gemspec
      /specifications/foo-1.0.1.gemspec
      /specifications/foo-1.0.gemspec
    ]
    expected_files += ["/bin/bundle.bat", "/bin/bundler.bat"] if Gem.win_platform?

    expect(files.sort).to eq(expected_files.sort)
  end

  it "will automatically clean on bundle update when path has not been set", bundler: "5" do
    build_repo2

    install_gemfile <<-G
      source "https://gem.repo2"

      gem "foo"
    G

    update_repo2 do
      build_gem "foo", "1.0.1"
    end

    bundle "update", all: true

    files = Pathname.glob(local_gem_path("*", "*"))
    files.map! {|f| f.to_s.sub(local_gem_path.to_s, "") }
    expect(files.sort).to eq %w[
      /cache/foo-1.0.1.gem
      /gems/foo-1.0.1
      /specifications/foo-1.0.1.gemspec
    ]
  end

  it "does not clean automatically when path configured" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "myrack"
    G
    bundle_config "path vendor/bundle"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G
    bundle "install"

    should_have_gems "myrack-1.0.0", "thin-1.0"
  end

  it "does not clean on bundle update when path configured" do
    build_repo2

    gemfile <<-G
      source "https://gem.repo2"

      gem "foo"
    G
    bundle_config "path vendor/bundle"
    bundle "install"

    update_repo2 do
      build_gem "foo", "1.0.1"
    end

    bundle :update, all: true
    should_have_gems "foo-1.0", "foo-1.0.1"
  end

  it "only warns when bundle install cannot clean an unused gem", :permissions do
    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
      gem "myrack"
    G
    bundle_config "path vendor/bundle"
    bundle_config "clean true"
    bundle "install"

    stale_gem_path = vendored_gems("gems/foo-1.0")
    FileUtils.chmod(0o500, stale_gem_path)

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G
    bundle "install"

    expect(err).to include(stale_gem_path.to_s)
    expect(stale_gem_path).to exist
  ensure
    FileUtils.chmod(0o755, stale_gem_path) if stale_gem_path&.exist?
  end

  it "only warns when bundle update cannot clean an unused gem", :permissions do
    build_repo2

    gemfile <<-G
      source "https://gem.repo2"

      gem "foo"
    G
    bundle_config "path vendor/bundle"
    bundle_config "clean true"
    bundle "install"

    update_repo2 do
      build_gem "foo", "1.0.1"
    end

    stale_gem_path = vendored_gems("gems/foo-1.0")
    FileUtils.chmod(0o500, stale_gem_path)

    bundle :update, all: true

    expect(err).to include(stale_gem_path.to_s)
    expect(vendored_gems("gems/foo-1.0.1")).to exist
    expect(stale_gem_path).to exist
  ensure
    FileUtils.chmod(0o755, stale_gem_path) if stale_gem_path&.exist?
  end

  it "does not clean on bundle update when installing to system gems" do
    bundle_config "path.system true"

    build_repo2

    gemfile <<-G
      source "https://gem.repo2"

      gem "foo"
    G
    bundle "install"

    update_repo2 do
      build_gem "foo", "1.0.1"
    end
    bundle :update, all: true

    installed_gems_list
    expect(out).to include("foo (1.0.1, 1.0)")
  end

  it "cleans system gems when --force is used" do
    bundle_config "path.system true"

    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
      gem "myrack"
    G
    bundle :install

    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G
    bundle :install
    bundle "clean --force"

    expect(out).to include("Removing foo (1.0)")
    installed_gems_list
    expect(out).not_to include("foo (1.0)")
    expect(out).to include("myrack (1.0.0)")
  end

  describe "when missing permissions", :permissions do
    before { ENV["BUNDLE_PATH__SYSTEM"] = "true" }
    let(:system_cache_path) { system_gem_path("cache") }
    after do
      FileUtils.chmod(0o755, system_cache_path)
    end
    it "returns a helpful error message" do
      gemfile <<-G
        source "https://gem.repo1"

        gem "foo"
        gem "myrack"
      G
      bundle :install

      gemfile <<-G
        source "https://gem.repo1"

        gem "myrack"
      G
      bundle :install

      FileUtils.chmod(0o500, system_cache_path)

      bundle :clean, force: true, raise_on_error: false

      expect(err).to include(system_cache_path.to_s)
      expect(err).to include("grant write permissions")

      installed_gems_list
      expect(out).not_to include("foo (1.0)")
      expect(out).to include("myrack (1.0.0)")
    end
  end

  it "cleans git gems with a 7 length git revision" do
    build_git "foo"
    revision = revision_for(lib_path("foo-1.0"))

    gemfile <<-G
      source "https://gem.repo1"

      gem "foo", :git => "#{lib_path("foo-1.0")}"
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    # mimic 7 length git revisions in Gemfile.lock
    gemfile_lock = File.read(bundled_app_lock).split("\n")
    gemfile_lock.each_with_index do |line, index|
      gemfile_lock[index] = line[0..(11 + 7)] if line.include?("  revision:")
    end
    lockfile(bundled_app_lock, gemfile_lock.join("\n"))

    bundle_config "path vendor/bundle"
    bundle "install"

    bundle :clean

    expect(out).not_to include("Removing foo (1.0 #{revision[0..6]})")

    expect(vendored_gems("bundler/gems/foo-1.0-#{revision[0..6]}")).to exist
  end

  it "when using --force on system gems, it doesn't remove binaries" do
    bundle_config "path.system true"

    build_repo2 do
      build_gem "bindir" do |s|
        s.bindir = "exe"
        s.executables = "foo"
      end
    end

    gemfile <<-G
      source "https://gem.repo2"

      gem "bindir"
    G
    bundle :install

    bundle "clean --force"

    sys_exec "foo"

    expect(out).to eq("1.0")
  end

  it "when using --force, it doesn't remove default gem binaries" do
    default_irb_version = ruby "gem 'irb', '< 999999'; require 'irb'; puts IRB::VERSION", raise_on_error: false
    skip "irb isn't a default gem" if default_irb_version.empty?

    # simulate executable for default gem
    build_gem "irb", default_irb_version, to_system: true, default: true do |s|
      s.executables = "irb"
    end

    install_gemfile <<-G
      source "https://gem.repo2"
    G

    bundle "clean --force", env: { "BUNDLER_GEM_DEFAULT_DIR" => system_gem_path.to_s }

    expect(out).not_to include("Removing irb")
  end

  it "doesn't blow up on path gems without a .gemspec" do
    relative_path = "vendor/private_gems/bar-1.0"
    absolute_path = bundled_app(relative_path)
    FileUtils.mkdir_p("#{absolute_path}/lib/bar")
    File.open("#{absolute_path}/lib/bar/bar.rb", "wb") do |file|
      file.puts "module Bar; end"
    end

    gemfile <<-G
      source "https://gem.repo1"

      gem "foo"
      gem "bar", "1.0", :path => "#{relative_path}"
    G

    bundle_config "path vendor/bundle"
    bundle "install"
    bundle :clean
  end

  it "doesn't remove gems in dry-run mode with path set" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
    G

    bundle :install

    bundle "clean --dry-run"

    expect(out).not_to include("Removing foo (1.0)")
    expect(out).to include("Would have removed foo (1.0)")

    should_have_gems "thin-1.0", "myrack-1.0.0", "foo-1.0"

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "doesn't remove gems in dry-run mode with no path set" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
    G

    bundle :install

    bundle "clean --dry-run"

    expect(out).not_to include("Removing foo (1.0)")
    expect(out).to include("Would have removed foo (1.0)")

    should_have_gems "thin-1.0", "myrack-1.0.0", "foo-1.0"

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "doesn't store dry run as a config setting" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"
    bundle_config "dry_run false"

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
    G

    bundle :install

    bundle "clean"

    expect(out).to include("Removing foo (1.0)")
    expect(out).not_to include("Would have removed foo (1.0)")

    should_have_gems "thin-1.0", "myrack-1.0.0"
    should_not_have_gems "foo-1.0"

    expect(vendored_gems("bin/myrackup")).to exist
  end

  it "performs an automatic bundle install" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "foo"
    G

    bundle_config "path vendor/bundle"
    bundle_config "clean false"
    bundle "install"

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "weakling"
    G

    bundle_config "auto_install 1"
    bundle :clean
    expect(out).to include("Installing weakling 0.0.3")
    should_have_gems "thin-1.0", "myrack-1.0.0", "weakling-0.0.3"
    should_not_have_gems "foo-1.0"
  end

  it "doesn't remove extensions artifacts from bundled git gems after clean" do
    build_git "very_simple_git_binary", &:add_c_extension

    revision = revision_for(lib_path("very_simple_git_binary-1.0"))

    gemfile <<-G
      source "https://gem.repo1"

      gem "very_simple_git_binary", :git => "#{lib_path("very_simple_git_binary-1.0")}", :ref => "#{revision}"
    G

    bundle_config "path vendor/bundle"
    bundle "install"
    expect(vendored_gems("bundler/gems/extensions")).to exist
    expect(vendored_gems("bundler/gems/very_simple_git_binary-1.0-#{revision[0..11]}")).to exist

    bundle :clean
    expect(out).to be_empty

    expect(vendored_gems("bundler/gems/extensions")).to exist
    expect(vendored_gems("bundler/gems/very_simple_git_binary-1.0-#{revision[0..11]}")).to exist
  end

  it "removes extension directories" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "very_simple_binary"
      gem "simple_binary"
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    very_simple_binary_extensions_dir =
      Pathname.glob("#{vendored_gems}/extensions/*/*/very_simple_binary-1.0").first

    simple_binary_extensions_dir =
      Pathname.glob("#{vendored_gems}/extensions/*/*/simple_binary-1.0").first

    expect(very_simple_binary_extensions_dir).to exist
    expect(simple_binary_extensions_dir).to exist

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "simple_binary"
    G

    bundle "install"
    bundle :clean
    expect(out).to eq("Removing very_simple_binary (1.0)")

    expect(very_simple_binary_extensions_dir).not_to exist
    expect(simple_binary_extensions_dir).to exist
  end

  it "removes git extension directories" do
    build_git "very_simple_git_binary", &:add_c_extension

    revision = revision_for(lib_path("very_simple_git_binary-1.0"))
    short_revision = revision[0..11]

    gemfile <<-G
      source "https://gem.repo1"

      gem "thin"
      gem "very_simple_git_binary", :git => "#{lib_path("very_simple_git_binary-1.0")}", :ref => "#{revision}"
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    very_simple_binary_extensions_dir =
      Pathname.glob("#{vendored_gems}/bundler/gems/extensions/*/*/very_simple_git_binary-1.0-#{short_revision}").first

    expect(very_simple_binary_extensions_dir).to exist

    gemfile <<-G
      source "https://gem.repo1"
      gem "very_simple_git_binary", :git => "#{lib_path("very_simple_git_binary-1.0")}", :ref => "#{revision}"
    G

    bundle "install"
    bundle :clean
    expect(out).to include("Removing thin (1.0)")
    expect(very_simple_binary_extensions_dir).to exist

    gemfile <<-G
      source "https://gem.repo1"
    G

    bundle "install"
    bundle :clean
    expect(out).to eq("Removing very_simple_git_binary-1.0 (#{short_revision})")

    expect(very_simple_binary_extensions_dir).not_to exist
  end

  it "keeps git extension directories when excluded by group" do
    build_git "very_simple_git_binary", &:add_c_extension

    revision = revision_for(lib_path("very_simple_git_binary-1.0"))
    short_revision = revision[0..11]

    gemfile <<-G
      source "https://gem.repo1"

      group :development do
        gem "very_simple_git_binary", :git => "#{lib_path("very_simple_git_binary-1.0")}", :ref => "#{revision}"
      end
    G

    bundle :lock
    bundle_config "without development"
    bundle_config "path vendor/bundle"
    bundle "install", verbose: true
    bundle :clean

    very_simple_binary_extensions_dir =
      Pathname.glob("#{vendored_gems}/bundler/gems/extensions/*/*/very_simple_git_binary-1.0-#{short_revision}").first

    expect(very_simple_binary_extensions_dir).to be_nil
  end

  it "does not remove the bundler version currently running" do
    gemfile <<-G
      source "https://gem.repo1"

      gem "myrack"
    G

    bundle_config "path vendor/bundle"
    bundle "install"

    version = Bundler.gem_version.to_s
    # Simulate that the locked bundler version is installed in the bundle path
    # by creating the gem directory and gemspec (as would happen after bundle install with that version)
    Pathname(vendored_gems("cache/bundler-#{version}.gem")).tap do |path|
      FileUtils.touch(path)
    end
    FileUtils.touch(vendored_gems("gems/bundler-#{version}"))
    Pathname(vendored_gems("specifications/bundler-#{version}.gemspec")).tap do |path|
      path.write(<<~GEMSPEC)
        Gem::Specification.new do |s|
          s.name = "bundler"
          s.version = "#{version}"
          s.authors = ["bundler team"]
          s.summary = "The best way to manage your application's dependencies"
        end
      GEMSPEC
    end

    should_have_gems "bundler-#{version}"

    bundle :clean

    should_have_gems "bundler-#{version}"
  end
end
