# frozen_string_literal: true

RSpec.describe "bundler plugin install" do
  before do
    build_repo2 do
      build_plugin "foo"
      build_plugin "kung-foo"
    end
  end

  it "shows proper message when gem in not found in the source" do
    bundle "plugin install no-foo --source https://gem.repo1", raise_on_error: false

    expect(err).to include("Could not find")
    plugin_should_not_be_installed("no-foo")
  end

  it "installs from rubygems source" do
    bundle "plugin install foo --source https://gem.repo2"

    expect(out).to include("Installed plugin foo")
    plugin_should_be_installed("foo")
  end

  it "installs from rubygems source in frozen mode" do
    bundle "plugin install foo --source https://gem.repo2", env: { "BUNDLE_DEPLOYMENT" => "true" }

    expect(out).to include("Installed plugin foo")
    plugin_should_be_installed("foo")
  end

  it "installs from sources configured as Gem.sources without any flags" do
    bundle "plugin install foo", artifice: "compact_index", env: { "BUNDLER_SPEC_GEM_SOURCES" => "https://gem.repo2" }

    expect(out).to include("Installed plugin foo")
    plugin_should_be_installed("foo")
  end

  it "shows help when --help flag is given" do
    with_fake_man do
      bundle "plugin install --help"
    end

    expect(out).to include("bundle-plugin.1")
  end

  context "plugin is already installed" do
    before do
      bundle "plugin install foo --source https://gem.repo2"
    end

    it "doesn't install plugin again" do
      bundle "plugin install foo --source https://gem.repo2"
      expect(out).not_to include("Installing plugin foo")
      expect(out).not_to include("Installed plugin foo")
    end
  end

  it "installs multiple plugins" do
    bundle "plugin install foo kung-foo --source https://gem.repo2"

    expect(out).to include("Installed plugin foo")
    expect(out).to include("Installed plugin kung-foo")

    plugin_should_be_installed("foo", "kung-foo")
  end

  it "installs a plugin with dependencies, without registering them as plugins" do
    update_repo2 do
      build_gem "foo-dep"
      build_plugin "foo-with-dep" do |s|
        s.add_dependency "foo-dep"
      end
    end

    bundle "plugin install foo-with-dep --source https://gem.repo2"

    expect(out).to include("Installed plugin foo-with-dep")
    plugin_should_be_installed("foo-with-dep")
    plugin_should_not_be_installed("foo-dep")
  end

  it "uses the same version for multiple plugins" do
    update_repo2 do
      build_plugin "foo", "1.1"
      build_plugin "kung-foo", "1.1"
    end

    bundle "plugin install foo kung-foo --version '1.0' --source https://gem.repo2"

    expect(out).to include("Installing foo 1.0")
    expect(out).to include("Installing kung-foo 1.0")
    plugin_should_be_installed("foo", "kung-foo")
  end

  it "installs the latest version if not installed" do
    update_repo2 do
      build_plugin "foo", "1.1"
    end

    bundle "plugin install foo --version 1.0 --source https://gem.repo2 --verbose"
    expect(out).to include("Installing foo 1.0")

    bundle "plugin install foo --source https://gem.repo2 --verbose"
    expect(out).to include("Installing foo 1.1")

    bundle "plugin install foo --source https://gem.repo2 --verbose"
    expect(out).to include("Using foo 1.1")
  end

  it "raises an error when when --branch specified" do
    bundle "plugin install foo --branch main --source https://gem.repo2", raise_on_error: false

    expect(out).not_to include("Installed plugin foo")

    expect(err).to include("--branch can only be used with git sources")
  end

  it "raises an error when --ref specified" do
    bundle "plugin install foo --ref v1.2.3 --source https://gem.repo2", raise_on_error: false

    expect(err).to include("--ref can only be used with git sources")
  end

  it "raises error when both --branch and --ref options are specified" do
    bundle "plugin install foo --source https://gem.repo2 --branch main --ref v1.2.3", raise_on_error: false

    expect(out).not_to include("Installed plugin foo")

    expect(err).to include("You cannot specify `--branch` and `--ref` at the same time.")
  end

  it "works with different load paths" do
    build_repo2 do
      build_plugin "testing" do |s|
        s.write "plugins.rb", <<-RUBY
          require "fubar"
          class Test < Bundler::Plugin::API
            command "check2"

            def exec(command, args)
              puts "mate"
            end
          end
        RUBY
        s.require_paths = %w[lib src]
        s.write("src/fubar.rb")
      end
    end
    bundle "plugin install testing --source https://gem.repo2"

    bundle "check2", "no-color" => false
    expect(out).to eq("mate")
  end

  context "malformatted plugin" do
    it "fails when plugins.rb is missing" do
      update_repo2 do
        build_plugin "foo", "1.1"
        build_plugin "kung-foo", "1.1"
      end

      bundle "plugin install foo kung-foo --version '1.0' --source https://gem.repo2"

      expect(out).to include("Installing foo 1.0")
      expect(out).to include("Installing kung-foo 1.0")
      plugin_should_be_installed("foo", "kung-foo")

      update_repo2 do
        build_gem "charlie"
      end

      bundle "plugin install charlie --source https://gem.repo2", raise_on_error: false

      expect(err).to include("Failed to install plugin `charlie`, due to Bundler::Plugin::MalformattedPlugin (plugins.rb was not found in the plugin.)")

      expect(global_plugin_gem("charlie-1.0")).not_to be_directory

      plugin_should_be_installed("foo", "kung-foo")
      plugin_should_not_be_installed("charlie")
    end

    it "fails when plugins.rb throws exception on load" do
      build_repo2 do
        build_plugin "chaplin" do |s|
          s.write "plugins.rb", <<-RUBY
            raise RuntimeError, "threw exception on load"
          RUBY
        end
      end

      bundle "plugin install chaplin --source https://gem.repo2", raise_on_error: false

      expect(global_plugin_gem("chaplin-1.0")).not_to be_directory

      plugin_should_not_be_installed("chaplin")
    end
  end

  context "git plugins" do
    it "installs form a git source" do
      build_git "foo" do |s|
        s.write "plugins.rb"
      end

      bundle "plugin install foo --git #{lib_path("foo-1.0")}"

      expect(out).to include("Installed plugin foo")
      plugin_should_be_installed("foo")
    end

    it "installs form a local git source" do
      build_git "foo" do |s|
        s.write "plugins.rb"
      end

      bundle "plugin install foo --git #{lib_path("foo-1.0")}"

      expect(out).to include("Installed plugin foo")
      plugin_should_be_installed("foo")
    end
  end

  context "path plugins" do
    it "installs from a path source" do
      build_lib "path_plugin" do |s|
        s.write "plugins.rb"
      end
      bundle "plugin install path_plugin --path #{lib_path("path_plugin-1.0")}"

      expect(out).to include("Installed plugin path_plugin")
      plugin_should_be_installed("path_plugin")
    end

    it "installs from a relative path source" do
      build_lib "path_plugin" do |s|
        s.write "plugins.rb"
      end
      path = lib_path("path_plugin-1.0").relative_path_from(bundled_app)
      bundle "plugin install path_plugin --path #{path}"

      expect(out).to include("Installed plugin path_plugin")
      plugin_should_be_installed("path_plugin")
    end

    it "installs from a relative path source when inside an app" do
      allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(bundled_app_gemfile)
      gemfile ""

      build_lib "ga-plugin" do |s|
        s.write "plugins.rb"
      end

      path = lib_path("ga-plugin-1.0").relative_path_from(bundled_app)
      bundle "plugin install ga-plugin --path #{path}"

      plugin_should_be_installed("ga-plugin")
      expect(local_plugin_gem("foo-1.0")).not_to be_directory
    end

    it "installs a second plugin from a non-ASCII path without a UTF-8 locale" do
      env = { "LC_ALL" => "C" }

      %w[path_plugin other_plugin].each do |name|
        build_lib name, path: lib_path("♥/#{name}") do |s|
          s.write "plugins.rb"
        end
        bundle "plugin install #{name} --path #{lib_path("♥/#{name}")}", env: env
      end

      plugin_should_be_installed("path_plugin", "other_plugin")
    end

    it "keeps a non-ASCII plugin path when a gemrc is loaded without a UTF-8 locale" do
      create_file home(".gemrc"), "gem: --no-document\n"
      ENV["GEMRC"] = home(".gemrc").to_s
      ENV["LC_ALL"] = "C"

      build_lib "path_plugin", path: lib_path("♥/path_plugin") do |s|
        s.write "plugins.rb"
      end
      bundle "plugin install path_plugin --path #{lib_path("♥/path_plugin")}"
      bundle "plugin install foo --source https://gem.repo2"

      plugin_should_be_installed("path_plugin", "foo")
    end

    it "does not delete the source directory when the plugin fails to load" do
      build_lib "path_plugin" do |s|
        s.write "plugins.rb", "raise 'boom'"
      end
      path = lib_path("path_plugin-1.0")

      bundle "plugin install path_plugin --path #{path}", raise_on_error: false

      expect(err).to include("boom")
      expect(path).to be_a_directory
      expect(path.join("plugins.rb")).to be_file
      plugin_should_not_be_installed("path_plugin")
    end

    it "does not delete a source directory inside the plugin root when the plugin fails to load" do
      path = home(".bundle", "plugin", "path_plugin")
      build_lib "path_plugin", path: path do |s|
        s.write "plugins.rb", "raise 'boom'"
      end

      bundle "plugin install path_plugin --path #{path}", raise_on_error: false

      expect(err).to include("Failed to install plugin `path_plugin`")
      expect(path.join("plugins.rb")).to be_file
      plugin_should_not_be_installed("path_plugin")
    end
  end

  context "Gemfile eval" do
    before do
      allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(bundled_app_gemfile)
    end

    it "installs plugins listed in gemfile" do
      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo'
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installed plugin foo")

      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed("foo")
    end

    it "installs plugins with dependencies, without registering them as plugins" do
      update_repo2 do
        build_gem "foo-dep"
        build_plugin "foo-with-dep" do |s|
          s.add_dependency "foo-dep"
        end
      end

      install_gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo-with-dep'
      G

      expect(out).to include("Installed plugin foo-with-dep")
      plugin_should_be_installed("foo-with-dep")
      plugin_should_not_be_installed("foo-dep")
    end

    it "updates a plugin with bundle update" do
      install_gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo'
      G

      plugin_should_be_installed_with_version("foo", "1.0")

      update_repo2 do
        build_plugin "foo", "1.1"
      end

      bundle "update foo"

      plugin_should_be_installed_with_version("foo", "1.1")
    end

    it "updates a plugin that is not installed locally" do
      install_gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo'
      G

      plugin_should_be_installed_with_version("foo", "1.0")

      update_repo2 do
        build_plugin "foo", "1.1"
      end

      # simulate a machine where the plugin has not been installed yet
      FileUtils.rm_rf bundled_app(".bundle/plugin")

      bundle "update foo"

      plugin_should_be_installed_with_version("foo", "1.1")
    end

    it "applies --cooldown to plugins installed by bundle update" do
      now = Time.now.utc
      build_repo3 do
        build_plugin "ripe_plugin", "1.0.0" do |s|
          s.date = now - (30 * 86_400)
        end
        build_plugin "ripe_plugin", "2.0.0" do |s|
          s.date = now - (1 * 86_400)
        end
      end

      gemfile <<-G
        source "https://gem.repo3"
        plugin "ripe_plugin"
      G

      bundle "update --all --cooldown 7", artifice: "compact_index_v2"

      plugin_should_be_installed_with_version("ripe_plugin", "1.0.0")
    end

    it "overrides the index with the new plugin version" do
      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "1.0"
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      update_repo2 do
        build_plugin "foo", "2.0.0"
      end

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "2.0"
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expected = system_gem_path("gems", "foo-2.0.0", "lib").to_s
      expect(Bundler::Plugin.index.load_paths("foo")).to eq([expected])
    end

    it "respects bundler groups" do
      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo'
        gem 'myrack', "1.0.0"
      G

      bundle "install", env: { "BUNDLE_WITHOUT" => "default" }

      expect(out).to include("Bundle complete! 2 Gemfile dependencies, 0 gems now installed.")
    end

    it "accepts plugin version" do
      update_repo2 do
        build_plugin "foo", "1.1.0"
      end

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "1.0"
      G

      bundle "install"

      expect(out).to include("Installing foo 1.0")

      plugin_should_be_installed("foo")

      expect(out).to include("Bundle complete!")
    end

    it "installs plugins in included groups" do
      gemfile <<-G
        source 'https://gem.repo2'
        group :development do
          plugin 'foo'
        end
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installed plugin foo")

      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed("foo")
    end

    it "does not install plugins in excluded groups" do
      gemfile <<-G
        source 'https://gem.repo2'
        group :development do
          plugin 'foo'
        end
        gem 'myrack', "1.0.0"
      G

      bundle "config set --local without development"
      bundle "install"

      expect(out).not_to include("Installed plugin foo")

      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_not_be_installed("foo")
    end

    it "upgrade plugins version listed in gemfile" do
      update_repo2 do
        build_plugin "foo", "1.4.0"
        build_plugin "foo", "1.5.0"
      end

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "1.4.0"
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installing foo 1.4.0")
      expect(out).to include("Installed plugin foo")
      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed_with_version("foo", "1.4.0")

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "1.5.0"
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installing foo 1.5.0")
      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed_with_version("foo", "1.5.0")
    end

    it "downgrade plugins version listed in gemfile" do
      update_repo2 do
        build_plugin "foo", "1.4.0"
        build_plugin "foo", "1.5.0"
      end

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "1.5.0"
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installing foo 1.5.0")
      expect(out).to include("Installed plugin foo")
      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed_with_version("foo", "1.5.0")

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo', "1.4.0"
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installing foo 1.4.0")
      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed_with_version("foo", "1.4.0")
    end

    it "install only plugins not installed yet listed in gemfile" do
      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo'
        gem 'myrack', "1.0.0"
      G

      2.times { bundle "install" }

      expect(out).to_not include("Fetching gem metadata")
      expect(out).to_not include("Fetching foo")
      expect(out).to_not include("Installed plugin foo")

      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed("foo")

      gemfile <<-G
        source 'https://gem.repo2'
        plugin 'foo'
        plugin 'kung-foo'
        gem 'myrack', "1.0.0"
      G

      bundle "install"

      expect(out).to include("Installing kung-foo")
      expect(out).to include("Installed plugin kung-foo")

      expect(out).to_not include("Fetching foo")
      expect(out).to_not include("Installed plugin foo")

      expect(out).to include("Bundle complete!")

      expect(the_bundle).to include_gems("myrack 1.0.0")
      plugin_should_be_installed("foo")
      plugin_should_be_installed("kung-foo")
    end

    it "accepts git sources" do
      build_git "ga-plugin" do |s|
        s.write "plugins.rb"
      end

      install_gemfile <<-G
        source "https://gem.repo1"
        plugin 'ga-plugin', :git => "#{lib_path("ga-plugin-1.0")}"
      G

      expect(out).to include("Installed plugin ga-plugin")
      plugin_should_be_installed("ga-plugin")
    end

    it "accepts path sources" do
      build_lib "ga-plugin" do |s|
        s.write "plugins.rb"
      end

      install_gemfile <<-G
        source "https://gem.repo1"
        plugin 'ga-plugin', :path => "#{lib_path("ga-plugin-1.0")}"
      G

      expect(out).to include("Installed plugin ga-plugin")
      plugin_should_be_installed("ga-plugin")
    end

    it "accepts relative path sources" do
      build_lib "ga-plugin" do |s|
        s.write "plugins.rb"
      end

      path = lib_path("ga-plugin-1.0").relative_path_from(bundled_app)
      install_gemfile <<-G
        source "https://gem.repo1"
        plugin 'ga-plugin', :path => "#{path}"
      G

      expect(out).to include("Installed plugin ga-plugin")
      plugin_should_be_installed("ga-plugin")
    end

    context "in deployment mode" do
      it "installs plugins" do
        install_gemfile <<-G
          source 'https://gem.repo2'
          plugin 'foo'
          gem 'myrack', "1.0.0"
        G

        expect(out).to include("Installed plugin foo")

        bundle_config "deployment true"
        bundle "install"

        expect(out).to include("Bundle complete!")

        expect(the_bundle).to include_gems("myrack 1.0.0")
        plugin_should_be_installed("foo")
      end
    end

    context "plugins in the lockfile" do
      it "includes plugins as dependencies for a new lockfile" do
        install_gemfile <<-G
          source 'https://gem.repo2'
          plugin 'foo'
          gem 'myrack', "1.0.0"
        G

        expect(the_bundle).to include_gems("foo 1.0.0")
      end

      it "includes plugins as dependencies for an existing lockfile" do
        install_gemfile <<-G
          source 'https://gem.repo2'
          gem 'myrack', "1.0.0"
        G

        expect(the_bundle).not_to include_gems("foo 1.0.0")

        install_gemfile <<-G
          source 'https://gem.repo2'
          plugin 'foo'
          gem 'myrack', "1.0.0"
        G

        expect(the_bundle).to include_gems("foo 1.0.0")
      end
    end

    context "when the plugin index is missing" do
      before do
        update_repo2 do
          build_plugin "eval-hook-plugin" do |s|
            s.write "plugins.rb", <<-RUBY
              Bundler::Plugin::API.hook Bundler::Plugin::Events::GEM_BEFORE_EVAL do |_gemfile, _lockfile|
                puts "eval-hook-plugin loaded"
              end
            RUBY
          end
        end

        install_gemfile <<-G
          source 'https://gem.repo2'
          plugin 'eval-hook-plugin'
          gem 'myrack', "1.0.0"
        G

        FileUtils.rm_rf(bundled_app(".bundle/plugin"))
      end

      it "registers a locked plugin that is already installed" do
        bundle "check"

        expect(out).to include("eval-hook-plugin loaded")
        plugin_should_be_installed("eval-hook-plugin")
      end

      it "does not install a locked plugin that is missing" do
        FileUtils.rm_rf(default_bundle_path("gems", "eval-hook-plugin-1.0"))
        FileUtils.rm_rf(default_bundle_path("specifications", "eval-hook-plugin-1.0.gemspec"))

        bundle "check", raise_on_error: false

        expect(out).not_to include("eval-hook-plugin loaded")
        expect(bundled_app(".bundle/plugin/index")).not_to exist
      end

      it "evaluates a Gemfile guarded by the plugin again once it is registered" do
        install_gemfile <<-G
          source 'https://gem.repo2'
          plugin 'eval-hook-plugin'
          return unless Plugin.loaded?('eval-hook-plugin')
          gem 'myrack', "1.0.0"
        G
        FileUtils.rm_rf(bundled_app(".bundle/plugin"))

        bundle "check"

        expect(lockfile).to include("myrack (1.0.0)")
      end

      it "loads the bundle when the plugin index cannot be written", :permissions do
        FileUtils.rm_rf(bundled_app(".bundle"))
        FileUtils.chmod(0o555, bundled_app)

        ruby <<-RUBY
          require "bundler/setup"
          puts "loaded"
        RUBY

        expect(out).to include("loaded")
        expect(bundled_app(".bundle")).not_to exist
      ensure
        FileUtils.chmod(0o755, bundled_app)
      end
    end

    context "when an installed source plugin is shadowed by a registered plugin" do
      before do
        mpath_plugin = <<-RUBY
          class MPath < Bundler::Plugin::API
            source "mpath"

            def fetch_gemspec_files
              []
            end
          end
        RUBY

        update_repo2 do
          build_plugin "another-mpath" do |s|
            s.write "plugins.rb", mpath_plugin
          end
          build_plugin "bundler-source-mpath" do |s|
            s.write "plugins.rb", mpath_plugin
          end
        end

        install_gemfile <<-G
          source 'https://gem.repo2'
          plugin 'another-mpath'
          gem 'bundler-source-mpath'
        G

        gemfile <<-G
          source 'https://gem.repo2'
          plugin 'another-mpath'
          source "#{lib_path("a-path-gem-1.0")}", :type => :mpath do
          end
          plugin 'bundler-source-mpath'
        G
      end

      it "does not remove the installed gem while registering plugins" do
        bundle "exec ruby -e \"puts :loaded\""

        expect(out).to include("loaded")

        expect(default_bundle_path("gems", "bundler-source-mpath-1.0")).to exist
      end
    end
  end

  context "inline gemfiles" do
    it "installs the listed plugins" do
      code = <<-RUBY
        require "bundler/inline"

        gemfile do
          source 'https://gem.repo2'
          plugin 'foo'
        end
      RUBY

      ruby code, artifice: "compact_index", env: { "BUNDLER_VERSION" => Bundler::VERSION }

      allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(bundled_app_gemfile)
      plugin_should_be_installed("foo")
    end
  end

  describe "local plugin" do
    it "is installed when inside an app" do
      allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(bundled_app_gemfile)
      gemfile ""
      bundle "plugin install foo --source https://gem.repo2"

      plugin_should_be_installed("foo")
      expect(local_plugin_gem("foo-1.0")).to be_directory
    end

    context "conflict with global plugin" do
      before do
        update_repo2 do
          build_plugin "fubar" do |s|
            s.write "plugins.rb", <<-RUBY
              class Fubar < Bundler::Plugin::API
                command "shout"

                def exec(command, args)
                  puts "local_one"
                end
              end
            RUBY
          end
        end

        # inside the app
        gemfile "source 'https://gem.repo2'\nplugin 'fubar'"
        bundle "install"

        update_repo2 do
          build_plugin "fubar", "1.1" do |s|
            s.write "plugins.rb", <<-RUBY
              class Fubar < Bundler::Plugin::API
                command "shout"

                def exec(command, args)
                  puts "global_one"
                end
              end
            RUBY
          end
        end

        # outside the app
        bundle "plugin install fubar --source https://gem.repo2", dir: tmp
      end

      it "inside the app takes precedence over global plugin" do
        bundle "shout"
        expect(out).to eq("local_one")
      end

      it "outside the app global plugin is used" do
        bundle "shout", dir: tmp
        expect(out).to eq("global_one")
      end
    end
  end
end
