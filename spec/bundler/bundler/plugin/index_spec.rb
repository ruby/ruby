# frozen_string_literal: true

RSpec.describe Bundler::Plugin::Index do
  Index = Bundler::Plugin::Index

  before do
    allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(bundled_app_gemfile)
    gemfile "source 'https://gem.repo1'"
    path = lib_path(plugin_name)
    index.register_plugin("new-plugin", path.to_s, [path.join("lib").to_s], commands, sources, hooks)
  end

  let(:plugin_name) { "new-plugin" }
  let(:commands) { [] }
  let(:sources) { [] }
  let(:hooks) { [] }

  subject(:index) { Index.new }

  describe "#register plugin" do
    it "is available for retrieval" do
      expect(index.plugin_path(plugin_name)).to eq(lib_path(plugin_name))
    end

    it "load_paths is available for retrieval" do
      expect(index.load_paths(plugin_name)).to eq([lib_path(plugin_name).join("lib").to_s])
    end

    it "is not registered when the index cannot be saved" do
      path = lib_path("unsaved-plugin")
      allow(index).to receive(:save_index).and_raise(Bundler::PermissionError.new(index.index_file))

      expect do
        index.register_plugin("unsaved-plugin", path.to_s, [path.join("lib").to_s], ["unsaved"], ["unsaved"], ["after-bar"])
      end.to raise_error(Bundler::PermissionError)

      expect(index.installed?("unsaved-plugin")).to be_nil
      expect(index.command_plugin("unsaved")).to be_nil
      expect(index.source_plugin("unsaved")).to be_nil
      expect(index.hook_plugins("after-bar")).to be_empty
    end

    it "keeps the index file when the new index cannot be dumped" do
      allow(Bundler::SharedHelpers).to receive(:dump_yaml).and_raise(Encoding::CompatibilityError)

      path = lib_path("unsaved-plugin")
      expect do
        index.register_plugin("unsaved-plugin", path.to_s, [path.join("lib").to_s], [], [], [])
      end.to raise_error(Encoding::CompatibilityError)
      expect(index.index_file.read).to include(plugin_name)
    end

    it "is persistent" do
      new_index = Index.new
      expect(new_index.plugin_path(plugin_name)).to eq(lib_path(plugin_name))
    end

    it "load_paths are persistent" do
      new_index = Index.new
      expect(new_index.load_paths(plugin_name)).to eq([lib_path(plugin_name).join("lib").to_s])
    end

    it "reads empty sections that the serializer of RubyGems < 4.1 loads as a string" do
      index.index_file.write(<<~YAML)
        ---
        commands: "{}"
        hooks: "{}"
        load_paths:
          #{plugin_name}:
            - #{lib_path(plugin_name).join("lib")}
        plugin_paths:
          #{plugin_name}: #{lib_path(plugin_name)}
        sources: "{}"
      YAML

      new_index = Index.new
      expect(new_index.plugin_path(plugin_name)).to eq(lib_path(plugin_name))
      expect(new_index.load_paths(plugin_name)).to eq([lib_path(plugin_name).join("lib").to_s])
    end
  end

  describe "commands" do
    let(:commands) { ["newco"] }

    it "returns the plugins name on query" do
      expect(index.command_plugin("newco")).to eq(plugin_name)
    end

    it "raises error on conflict" do
      expect do
        index.register_plugin("aplugin", lib_path("aplugin").to_s, lib_path("aplugin").join("lib").to_s, ["newco"], [], [])
      end.to raise_error(Index::CommandConflict)
    end

    it "is persistent" do
      new_index = Index.new
      expect(new_index.command_plugin("newco")).to eq(plugin_name)
    end
  end

  describe "source" do
    let(:sources) { ["new_source"] }

    it "returns the plugins name on query" do
      expect(index.source_plugin("new_source")).to eq(plugin_name)
    end

    it "raises error on conflict" do
      expect do
        index.register_plugin("aplugin", lib_path("aplugin").to_s, lib_path("aplugin").join("lib").to_s, [], ["new_source"], [])
      end.to raise_error(Index::SourceConflict)
    end

    it "is persistent" do
      new_index = Index.new
      expect(new_index.source_plugin("new_source")).to eq(plugin_name)
    end
  end

  describe "hook" do
    let(:hooks) { ["after-bar"] }

    it "returns the plugins name on query" do
      expect(index.hook_plugins("after-bar")).to include(plugin_name)
    end

    it "is persistent" do
      new_index = Index.new
      expect(new_index.hook_plugins("after-bar")).to eq([plugin_name])
    end

    it "only registers a gem once for an event" do
      path = lib_path(plugin_name)
      index.register_plugin(plugin_name,
        path.to_s,
        [path.join("lib").to_s],
        commands,
        sources,
        hooks + hooks)
      expect(index.hook_plugins("after-bar")).to eq([plugin_name])
    end

    it "is gone after unregistration" do
      expect(index.index_file.read).to include("after-bar:\n    - new-plugin\n")
      index.unregister_plugin(plugin_name)
      expect(index.index_file.read).to_not include("after-bar")
    end

    context "that are not registered" do
      let(:file) { double("index-file") }

      before do
        index.hook_plugins("not-there")
        allow(File).to receive(:open).and_yield(file)
      end

      it "should not save it with next registered hook" do
        expect(file).to receive(:puts) do |content|
          expect(content).not_to include("not-there")
        end

        index.register_plugin("aplugin", lib_path("aplugin").to_s, lib_path("aplugin").join("lib").to_s, [], [], [])
      end
    end
  end

  describe "global index" do
    before do
      allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(nil)

      Bundler::Plugin.reset!
      path = lib_path("gplugin")
      index.register_plugin("gplugin", path.to_s, [path.join("lib").to_s], [], ["glb_source"], [])
    end

    it "skips sources" do
      new_index = Index.new
      expect(new_index.source_plugin("glb_source")).to be_falsy
    end
  end

  describe "after conflict" do
    let(:commands) { ["foo"] }
    let(:sources) { ["bar"] }
    let(:hooks) { ["thehook"] }

    shared_examples "it cleans up" do
      it "the path" do
        expect(index.installed?("cplugin")).to be_falsy
      end

      it "the command" do
        expect(index.command_plugin("xfoo")).to be_falsy
      end

      it "the source" do
        expect(index.source_plugin("xbar")).to be_falsy
      end

      it "the hook" do
        expect(index.hook_plugins("xthehook")).to be_empty
      end
    end

    context "on command conflict it cleans up" do
      before do
        expect do
          path = lib_path("cplugin")
          index.register_plugin("cplugin", path.to_s, [path.join("lib").to_s], ["foo"], ["xbar"], ["xthehook"])
        end.to raise_error(Index::CommandConflict)
      end

      include_examples "it cleans up"
    end

    context "on source conflict it cleans up" do
      before do
        expect do
          path = lib_path("cplugin")
          index.register_plugin("cplugin", path.to_s, [path.join("lib").to_s], ["xfoo"], ["bar"], ["xthehook"])
        end.to raise_error(Index::SourceConflict)
      end

      include_examples "it cleans up"
    end

    context "on command and source conflict it cleans up" do
      before do
        expect do
          path = lib_path("cplugin")
          index.register_plugin("cplugin", path.to_s, [path.join("lib").to_s], ["foo"], ["bar"], ["xthehook"])
        end.to raise_error(Index::CommandConflict)
      end

      include_examples "it cleans up"
    end
  end

  describe "relative plugin paths" do
    let(:plugin_name) { "relative-plugin" }

    before do
      Bundler::Plugin.reset!
      allow(Bundler::SharedHelpers).to receive(:find_gemfile).and_return(bundled_app_gemfile)

      plugin_root = Bundler::Plugin.root
      FileUtils.mkdir_p(plugin_root)

      path = plugin_root.join(plugin_name)
      FileUtils.mkdir_p(path.join("lib"))

      index.register_plugin(plugin_name, path.to_s, [path.join("lib").to_s], [], [], [])
    end

    it "stores plugin paths relative to the plugin root" do
      require "yaml"
      data = YAML.load_file(index.index_file)

      expect(data["plugin_paths"][plugin_name]).to eq(plugin_name)
      expect(data["load_paths"][plugin_name]).to eq([File.join(plugin_name, "lib")])
    end

    it "expands relative paths to absolute on load" do
      require "rubygems/yaml_serializer"

      plugin_root = Bundler::Plugin.root

      relative_index = {
        "commands" => {},
        "hooks" => {},
        "load_paths" => { plugin_name => [File.join(plugin_name, "lib")] },
        "plugin_paths" => { plugin_name => plugin_name },
        "sources" => {},
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(relative_index) }

      new_index = Index.new
      expect(new_index.plugin_path(plugin_name)).to eq(plugin_root.join(plugin_name))
      expect(new_index.load_paths(plugin_name)).to eq([plugin_root.join(plugin_name, "lib").to_s])
    end

    it "ignores entries that climb out only after an interior parent reference" do
      require "rubygems/yaml_serializer"

      escaping_index = {
        "commands" => {},
        "hooks" => {},
        "load_paths" => { "escaping-plugin" => [File.join("escaping-plugin", "..", "..", "elsewhere", "lib")] },
        "plugin_paths" => { "escaping-plugin" => File.join("escaping-plugin", "..", "..", "elsewhere") },
        "sources" => {},
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(escaping_index) }

      new_index = Index.new

      expect(new_index.installed?("escaping-plugin")).to be_nil
      expect(new_index.load_paths("escaping-plugin")).to be_nil
    end

    it "reads a leading tilde in a relative path literally" do
      require "rubygems/yaml_serializer"

      plugin_root = Bundler::Plugin.root

      tilde_index = {
        "commands" => {},
        "hooks" => {},
        "load_paths" => { plugin_name => [File.join("~nosuchuser", "lib")] },
        "plugin_paths" => { plugin_name => "~nosuchuser" },
        "sources" => {},
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(tilde_index) }

      new_index = Index.new
      expect(new_index.plugin_path(plugin_name)).to eq(plugin_root.join("~nosuchuser"))
      expect(new_index.load_paths(plugin_name)).to eq([plugin_root.join("~nosuchuser", "lib").to_s])
    end

    it "keeps an absolute path that only looks like it is under the plugin root" do
      escaping_path = File.join(Bundler::Plugin.root.to_s, "..", "..", "escaping-plugin")

      index.register_plugin("escaping-plugin", escaping_path, [File.join(escaping_path, "lib")], [], [], [])

      new_index = Index.new
      expect(new_index.installed?("escaping-plugin")).to eq(escaping_path)
    end

    it "keeps paths outside the plugin root as absolute" do
      outside_path = tmp.join("outside", "external-plugin")
      FileUtils.mkdir_p(outside_path.join("lib"))

      index.register_plugin("external-plugin", outside_path.to_s, [outside_path.join("lib").to_s], [], [], [])

      require "yaml"
      data = YAML.load_file(index.index_file)

      expect(data["plugin_paths"]["external-plugin"]).to eq(outside_path.to_s)
      expect(data["load_paths"]["external-plugin"]).to eq([outside_path.join("lib").to_s])
    end

    it "ignores entries whose relative paths climb out of the plugin root" do
      require "rubygems/yaml_serializer"

      escaping_index = {
        "commands" => { "escape" => "escaping-plugin" },
        "hooks" => { "before-eval" => ["escaping-plugin", plugin_name] },
        "load_paths" => {
          "escaping-plugin" => ["../../elsewhere/lib"],
          plugin_name => [File.join(plugin_name, "lib")],
        },
        "plugin_paths" => { "escaping-plugin" => "../../elsewhere", plugin_name => plugin_name },
        "sources" => { "escape" => "escaping-plugin" },
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(escaping_index) }

      new_index = Index.new

      expect(new_index.installed?("escaping-plugin")).to be_nil
      expect(new_index.load_paths("escaping-plugin")).to be_nil
      expect(new_index.command_plugin("escape")).to be_nil
      expect(new_index.source_plugin("escape")).to be_nil
      expect(new_index.hook_plugins("before-eval")).to eq([plugin_name])
      expect(new_index.installed?(plugin_name)).to eq(Bundler::Plugin.root.join(plugin_name).to_s)
    end

    it "ignores entries whose load paths alone climb out of the plugin root" do
      require "rubygems/yaml_serializer"

      escaping_index = {
        "commands" => {},
        "hooks" => {},
        "load_paths" => { "escaping-plugin" => ["../../elsewhere/lib"] },
        "plugin_paths" => { "escaping-plugin" => "escaping-plugin" },
        "sources" => {},
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(escaping_index) }

      new_index = Index.new

      expect(new_index.installed?("escaping-plugin")).to be_nil
      expect(new_index.load_paths("escaping-plugin")).to be_nil
    end

    it "drops hook events whose plugins all climb out of the plugin root" do
      require "rubygems/yaml_serializer"

      escaping_index = {
        "commands" => {},
        "hooks" => { "before-eval" => ["escaping-plugin"] },
        "load_paths" => { "escaping-plugin" => ["../../elsewhere/lib"] },
        "plugin_paths" => { "escaping-plugin" => "../../elsewhere" },
        "sources" => {},
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(escaping_index) }

      new_index = Index.new
      new_index.register_plugin("aplugin", lib_path("aplugin").to_s, [lib_path("aplugin").join("lib").to_s], [], [], [])

      expect(new_index.index_file.read).to_not include("before-eval")
    end

    it "reads legacy index files with absolute paths" do
      require "rubygems/yaml_serializer"

      plugin_root = Bundler::Plugin.root
      absolute_path = plugin_root.join(plugin_name).to_s

      legacy_index = {
        "commands" => {},
        "hooks" => {},
        "load_paths" => { plugin_name => [File.join(absolute_path, "lib")] },
        "plugin_paths" => { plugin_name => absolute_path },
        "sources" => {},
      }

      File.open(index.index_file, "w") {|f| f.puts Gem::YAMLSerializer.dump(legacy_index) }

      new_index = Index.new
      expect(new_index.plugin_path(plugin_name)).to eq(Pathname.new(absolute_path))
      expect(new_index.load_paths(plugin_name)).to eq([File.join(absolute_path, "lib")])
    end
  end
end
