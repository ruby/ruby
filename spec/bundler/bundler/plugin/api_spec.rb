# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Plugin::API do
  context "plugin declarations" do
    let(:plugin_class) { handler_class }

    def handler_class
      Class.new(Bundler::Plugin::API) do
        def exec(command, args)
          [self.class, command, args]
        end
      end
    end

    def register(commands: [], sources: [], hooks: [])
      Bundler::Plugin.index.register_plugin("a-plugin", lib_path("a-plugin").to_s, [], commands, sources, hooks)
    end

    describe "#command" do
      before { register commands: ["meh"] }

      it "declares a command plugin with same class as handler" do
        plugin_class.command "meh"

        expect(Bundler::Plugin.exec_command("meh", ["arg"])).to eq([plugin_class, "meh", ["arg"]])
      end

      it "accepts another class as argument that handles the command" do
        new_class = handler_class
        plugin_class.command "meh", new_class

        expect(Bundler::Plugin.exec_command("meh", ["arg"])).to eq([new_class, "meh", ["arg"]])
      end
    end

    describe "#source" do
      before { register sources: ["a_source"] }

      it "declares a source plugin with same class as handler" do
        plugin_class.source "a_source"

        expect(Bundler::Plugin.source("a_source")).to be(plugin_class)
      end

      it "accepts another class as argument that handles the command" do
        new_class = Class.new
        plugin_class.source "a_source", new_class

        expect(Bundler::Plugin.source("a_source")).to be(new_class)
      end
    end

    describe "#hook" do
      it "accepts a block and passes it to Plugin module" do
        build_lib "a-plugin", path: lib_path("a-plugin") do |s|
          s.write "plugins.rb"
        end
        register hooks: ["before-install-all"]

        calls = []
        Bundler::Plugin::API.hook("before-install-all") {|arg| calls << arg }
        Bundler::Plugin.hook("before-install-all", :dependencies)

        expect(calls).to eq([:dependencies])
      end
    end
  end

  context "bundler interfaces provided" do
    subject(:api) { Class.new(Bundler::Plugin::API).new }

    # A test of delegation
    it "provides the Bundler's functions" do
      expect(api.app_cache("custom")).to eq(Bundler.app_cache("custom"))
    end

    it "includes Bundler::SharedHelpers' functions" do
      expect(Bundler).not_to respond_to(:digest)
      expect(api.digest(:SHA1)).to eq(Bundler::SharedHelpers.digest(:SHA1))
    end

    context "#tmp" do
      it "provides a tmp dir" do
        expect(api.tmp("mytmp")).to be_directory
      end

      it "accepts multiple names for suffix" do
        expect(api.tmp("myplugin", "download")).to be_directory
      end
    end
  end
end
