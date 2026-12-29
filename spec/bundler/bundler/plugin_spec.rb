# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Plugin do
  Plugin = Bundler::Plugin

  let(:index) { Plugin.index }

  before do
    build_lib "new-plugin", path: lib_path("new-plugin") do |s|
      s.write "plugins.rb"
    end

    build_lib "another-plugin", path: lib_path("another-plugin") do |s|
      s.write "plugins.rb"
    end
  end

  def register(name, load_paths: [], commands: [], sources: [], hooks: [])
    index.register_plugin(name, lib_path(name).to_s, load_paths, commands, sources, hooks)
  end

  describe "list command" do
    context "when no plugins are installed" do
      it "outputs no plugins installed" do
        ui = record_ui { subject.list }
        expect(ui.calls(:info)).to eq([["No plugins installed"]])
      end
    end

    context "with installed plugins" do
      before do
        register "plug1", commands: %w[c11 c12]
        register "plug2", commands: %w[c21 c22]
      end
      it "list plugins followed by commands" do
        expected_output = "plug1\n-----\n  c11\n  c12\n\nplug2\n-----\n  c21\n  c22\n\n"
        ui = record_ui { subject.list }
        expect(ui.calls(:info)).to eq([[expected_output]])
      end
    end
  end

  describe "install command" do
    it "passes the name and options to installer" do
      build_repo2 do
        build_plugin "new-plugin", %w[1.0 1.1 2.0]
        build_plugin "another-plugin"
      end

      subject.install ["new-plugin"], version: "~> 1.0", source: file_uri_for(gem_repo2)

      expect(index.installed_plugins).to eq(["new-plugin"])
      expect(index.plugin_path("new-plugin")).to eq(global_plugin_gem("new-plugin-1.1"))
    end

    it "validates the installed plugin" do
      FileUtils.rm lib_path("new-plugin/plugins.rb")

      expect { subject.install ["new-plugin"], path: lib_path("new-plugin").to_s }.
        to raise_error(Plugin::PluginInstallError, /plugins\.rb was not found in the plugin/)
      expect(index.installed_plugins).to be_empty
    end

    it "registers the plugin with index" do
      subject.install ["new-plugin"], path: lib_path("new-plugin").to_s

      expect(index.plugin_path("new-plugin")).to eq(lib_path("new-plugin"))
      expect(index.load_paths("new-plugin")).to eq([lib_path("new-plugin").join("lib").to_s])
      expect(index.plugin_commands("new-plugin")).to be_empty
    end

    context "multiple plugins" do
      it "registers each of them" do
        subject.install ["new-plugin", "another-plugin"], path: lib_path.to_s

        expect(index.plugin_path("new-plugin")).to eq(lib_path("new-plugin"))
        expect(index.plugin_path("another-plugin")).to eq(lib_path("another-plugin"))
      end
    end
  end

  describe "evaluate gemfile for plugins" do
    before do
      ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
    end

    it "doesn't calls installer without any plugins" do
      gemfile <<-G
        source "#{file_uri_for(gem_repo1)}"
        gem "myrack"
      G
      # The installer needs a definition, which cannot be built from this lockfile.
      lockfile "<<<<<<< HEAD"

      subject.gemfile_install(bundled_app_gemfile, bundled_app_lock)

      expect(index.installed_plugins).to be_empty
    end

    context "with dependencies" do
      before do
        gemfile <<-G
          source "#{file_uri_for(gem_repo1)}"
          plugin "new-plugin", path: "#{lib_path("new-plugin")}"
          plugin "another-plugin", path: "#{lib_path("another-plugin")}"
        G
      end

      it "should validate the plugins" do
        FileUtils.rm lib_path("another-plugin/plugins.rb")

        expect { subject.gemfile_install(bundled_app_gemfile) }.
          to raise_error(Plugin::PluginInstallError, /`another-plugin`.*plugins\.rb was not found in the plugin/)
      end

      it "should register the plugins" do
        subject.gemfile_install(bundled_app_gemfile)

        expect(index.plugin_path("new-plugin")).to eq(lib_path("new-plugin"))
        expect(index.plugin_path("another-plugin")).to eq(lib_path("another-plugin"))
      end
    end

    context "with a plugin that handles a source of another one" do
      before do
        build_repo2 do
          build_plugin "bundler-source-news" do |s|
            s.write "plugins.rb", 'Class.new(Bundler::Plugin::API) { source "news" }'
          end
        end

        register "new-plugin", sources: ["news"]
      end

      it "skips and removes the plugin when it is inferred from a source" do
        gemfile <<-G
          source "#{file_uri_for(gem_repo2)}"
          source("https://example.com", type: "news") {}
        G

        subject.gemfile_install(bundled_app_gemfile)

        expect(index.installed_plugins).to eq(["new-plugin"])
        expect(default_bundle_path("gems", "bundler-source-news-1.0")).not_to exist
      end

      it "fails when the plugin is declared explicitly" do
        gemfile <<-G
          source "#{file_uri_for(gem_repo2)}"
          plugin "bundler-source-news"
          source("https://example.com", type: "news") {}
        G

        expect { subject.gemfile_install(bundled_app_gemfile) }.
          to raise_error(Plugin::PluginInstallError, /SourceConflict/)
        expect(index.installed_plugins).to eq(["new-plugin"])
      end
    end
  end

  describe "#command?" do
    it "returns true value for commands in index" do
      register "my-plugin", commands: ["newcommand"]
      result = subject.command? "newcommand"
      expect(result).to be_truthy
    end

    it "returns false value for commands not in index" do
      result = subject.command? "newcommand"
      expect(result).to be_falsy
    end
  end

  describe "#exec_command" do
    it "raises UndefinedCommandError when command is not found" do
      expect { subject.exec_command("newcommand", []) }.
        to raise_error(Plugin::UndefinedCommandError)
    end
  end

  describe "#source_plugin" do
    it "returns the plugin for sources in index" do
      register "my-plugin", sources: ["foo-source"]
      expect(subject.source_plugin("foo-source")).to eq "my-plugin"
    end

    it "returns nil value for source not in index" do
      expect(subject.source_plugin("foo-source")).to be_nil
    end
  end

  describe "#source" do
    it "raises UnknownSourceError when source is not found" do
      expect { subject.source("bar") }.
        to raise_error(Plugin::UnknownSourceError)
    end

    it "loads the plugin, if not loaded" do
      lib_path("new-plugin/plugins.rb").write('Class.new(Bundler::Plugin::API) { source "foo-bar" }')
      register "new-plugin", sources: ["foo-bar"]

      expect(subject.source("foo-bar").superclass).to eq(Bundler::Plugin::API)
      expect(subject.loaded?("new-plugin")).to be(true)
    end

    it "returns the class registered with #add_source" do
      register "plugin_name", sources: ["foo"]
      new_class = Class.new

      subject.add_source("foo", new_class)
      expect(subject.source("foo")).to be(new_class)
    end
  end

  describe "#from_lock" do
    it "returns instance of registered class initialized with locked opts" do
      opts = { "type" => "l_source", "remote" => "xyz", "other" => "random" }
      register "plugin_name", sources: ["l_source"]

      source_class = Struct.new(:opts)
      subject.add_source("l_source", source_class)

      source = subject.from_lock(opts)
      expect(source).to be_a(source_class)
      expect(source.opts).to include("type" => "l_source", "uri" => "xyz", "other" => "random")
    end

    it "returns an UnloadedSource when the plugin handling the source is not installed" do
      opts = { "type" => "missing_source", "remote" => "https://example.com/private" }

      source = subject.from_lock(opts)
      expect(source).to be_a(Plugin::UnloadedSource)
      expect(source.uri).to eq("https://example.com/private")
    end
  end

  describe "#root" do
    context "in app dir" do
      before do
        ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
      end

      it "returns plugin dir in app .bundle path" do
        expect(subject.root).to eq(bundled_app(".bundle/plugin"))
      end
    end

    context "outside app dir" do
      it "returns plugin dir in global bundle path" do
        expect(subject.root).to eq(home(".bundle/plugin"))
      end
    end
  end

  describe "#add_hook" do
    it "raises an ArgumentError on an unregistered event" do
      ran = false
      expect do
        Plugin.add_hook("unregistered-hook") { ran = true }
      end.to raise_error(ArgumentError)
      expect(ran).to be(false)
    end
  end

  describe "#hook" do
    before do
      build_lib "foo-plugin", path: lib_path("foo-plugin") do |s|
        s.write "plugins.rb", code
      end

      @old_constants = Bundler::Plugin::Events.constants.map {|name| [name, Bundler::Plugin::Events.const_get(name)] }
      Bundler::Plugin::Events.send(:reset)
      Bundler::Plugin::Events.send(:define, :EVENT1, "event-1")
      Bundler::Plugin::Events.send(:define, :EVENT2, "event-2")

      register "foo-plugin", hooks: [Bundler::Plugin::Events::EVENT1, Bundler::Plugin::Events::EVENT2]
    end

    after do
      Bundler::Plugin::Events.send(:reset)
      Hash[@old_constants].each do |name, value|
        Bundler::Plugin::Events.send(:define, name, value)
      end
    end

    let(:code) { <<-RUBY }
      Bundler::Plugin::API.hook("event-1") { puts "hook for event 1" }
    RUBY

    it "raises an ArgumentError on an unregistered event" do
      expect do
        Plugin.hook("unregistered-hook")
      end.to raise_error(ArgumentError)
    end

    it "executes the hook" do
      expect do
        Plugin.hook(Bundler::Plugin::Events::EVENT1)
      end.to output("hook for event 1\n").to_stdout
    end

    it "ignores blank plugin names in the index" do
      index.index_file.write(index.index_file.read.sub("event-1:\n", "event-1:\n    - \"\"\n    -\n"))
      Bundler::Plugin.reset!
      expect(Plugin.index.hook_plugins(Bundler::Plugin::Events::EVENT1)).to eq(["", nil, "foo-plugin"])

      expect do
        Plugin.hook(Bundler::Plugin::Events::EVENT1)
      end.to output("hook for event 1\n").to_stdout
    end

    context "single plugin declaring more than one hook" do
      let(:code) { <<-RUBY }
        Bundler::Plugin::API.hook(Bundler::Plugin::Events::EVENT1) {}
        Bundler::Plugin::API.hook(Bundler::Plugin::Events::EVENT2) {}
        puts "loaded"
      RUBY

      it "evals plugins.rb once" do
        expect do
          Plugin.hook(Bundler::Plugin::Events::EVENT1)
          Plugin.hook(Bundler::Plugin::Events::EVENT2)
        end.to output("loaded\n").to_stdout
      end
    end

    context "a block is passed" do
      let(:code) { <<-RUBY }
        Bundler::Plugin::API.hook(Bundler::Plugin::Events::EVENT1) { |&blk| blk.call }
      RUBY

      it "is passed to the hook" do
        expect do
          Plugin.hook(Bundler::Plugin::Events::EVENT1) { puts "win" }
        end.to output("win\n").to_stdout
      end
    end

    context "the plugin load_path is invalid" do
      before do
        register "foo-plugin", load_paths: ["invalid-file-name1", "invalid-file-name2"]
      end

      it "outputs a useful warning" do
        msg =
          "The following plugin paths don't exist: invalid-file-name1, invalid-file-name2.\n\n" \
          "This can happen if the plugin was " \
          "installed with a different version of Ruby that has since been uninstalled.\n\n" \
          "If you would like to reinstall the plugin, run:\n\n" \
          "bundler plugin uninstall foo-plugin && bundler plugin install foo-plugin\n\n" \
          "Continuing without installing plugin foo-plugin.\n"

        ui = record_ui { Plugin.hook(Bundler::Plugin::Events::EVENT1) }

        expect(ui.calls(:warn)).to eq([[msg]])
        expect(subject.loaded?("foo-plugin")).to be_falsey
      end
    end
  end
end
