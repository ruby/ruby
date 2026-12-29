# frozen_string_literal: true

Bundler::TestCase.describe Bundler::SourceList do
  before do
    ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s

    source_plugin.source "new_source"
    Bundler::Plugin.index.register_plugin("new-plugin", lib_path("new-plugin").to_s, [], [], ["new_source"], [])
  end

  let(:source_plugin) { Class.new(Bundler::Plugin::API) }

  subject(:source_list) { Bundler::SourceList.new }

  let(:global_rubygems_source) { Bundler::Source::Rubygems.new }
  let(:metadata_source) { Bundler::Source::Metadata.new }

  describe "adding sources" do
    before do
      source_list.add_path_source("path" => "/existing/path/to/gem")
      source_list.add_git_source("uri" => "git://existing-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://existing-rubygems.org"])
      source_list.add_plugin_source("new_source", "uri" => "https://some.url/a")
    end

    describe "#add_path_source" do
      before do
        @duplicate = source_list.add_path_source("path" => "/path/to/gem")
        @new_source = source_list.add_path_source("path" => "/path/to/gem")
      end

      it "returns the new path source" do
        expect(@new_source).to be_instance_of(Bundler::Source::Path)
      end

      it "passes the provided options to the new source" do
        expect(@new_source.options).to eq("path" => "/path/to/gem")
      end

      it "adds the source to the beginning of path_sources" do
        expect(source_list.path_sources.first).to equal(@new_source)
      end

      it "removes existing duplicates" do
        expect(source_list.path_sources.none? {|s| s.equal?(@duplicate) }).to be(true)
      end
    end

    describe "#add_git_source" do
      before do
        @duplicate = source_list.add_git_source("uri" => "git://host/path.git")
        @new_source = source_list.add_git_source("uri" => "git://host/path.git")
      end

      it "returns the new git source" do
        expect(@new_source).to be_instance_of(Bundler::Source::Git)
      end

      it "passes the provided options to the new source" do
        @new_source = source_list.add_git_source("uri" => "git://host/path.git")
        expect(@new_source.options).to eq("uri" => "git://host/path.git")
      end

      it "adds the source to the beginning of git_sources" do
        @new_source = source_list.add_git_source("uri" => "git://host/path.git")
        expect(source_list.git_sources.first).to equal(@new_source)
      end

      it "removes existing duplicates" do
        @duplicate = source_list.add_git_source("uri" => "git://host/path.git")
        @new_source = source_list.add_git_source("uri" => "git://host/path.git")
        expect(source_list.git_sources.none? {|s| s.equal?(@duplicate) }).to be(true)
      end

      context "with the git: protocol" do
        let(:msg) do
          "The git source `git://existing-git.org/path.git` " \
          "uses the `git` protocol, which transmits data without encryption. " \
          "Disable this warning with `bundle config set --local git.allow_insecure true`, " \
          "or switch to the `https` protocol to keep your data secure."
        end

        it "warns about git protocols" do
          ui = record_ui { source_list.add_git_source("uri" => "git://existing-git.org/path.git") }
          expect(ui.calls(:warn)).to eq([[msg]])
        end

        it "ignores git protocols on request" do
          Bundler.settings.temporary("git.allow_insecure": true)
          ui = record_ui { source_list.add_git_source("uri" => "git://existing-git.org/path.git") }
          expect(ui.calls(:warn)).not_to include([msg])
        end
      end
    end

    describe "#add_rubygems_source" do
      before do
        @duplicate = source_list.add_rubygems_source("remotes" => ["https://rubygems.org/"])
        @new_source = source_list.add_rubygems_source("remotes" => ["https://rubygems.org/"])
      end

      it "returns the new rubygems source" do
        expect(@new_source).to be_instance_of(Bundler::Source::Rubygems)
      end

      it "passes the provided options to the new source" do
        expect(@new_source.options).to eq("remotes" => ["https://rubygems.org/"])
      end

      it "adds the source to the beginning of rubygems_sources" do
        expect(source_list.rubygems_sources.first).to equal(@new_source)
      end

      it "removes duplicates" do
        expect(source_list.rubygems_sources.none? {|s| s.equal?(@duplicate) }).to be(true)
      end
    end

    describe "#add_global_rubygems_remote" do
      let!(:returned_source) { source_list.add_global_rubygems_remote("https://rubygems.org/") }

      it "returns the global rubygems source" do
        expect(returned_source).to be_instance_of(Bundler::Source::Rubygems)
      end

      it "adds the provided remote to the beginning of the global source" do
        source_list.add_global_rubygems_remote("https://othersource.org")
        expect(returned_source.remotes).to eq [
          Gem::URI("https://othersource.org/"),
          Gem::URI("https://rubygems.org/"),
        ]
      end

      it "records the per-remote cooldown when supplied" do
        source_list.add_global_rubygems_remote("https://othersource.org", cooldown: 7)
        expect(returned_source.cooldown_for(Gem::URI("https://othersource.org/"))).to eq(7)
        expect(returned_source.cooldown_for(Gem::URI("https://rubygems.org/"))).to be_nil
      end
    end

    describe "#add_plugin_source" do
      before do
        @duplicate = source_list.add_plugin_source("new_source", "uri" => "http://host/path.")
        @new_source = source_list.add_plugin_source("new_source", "uri" => "http://host/path.")
      end

      it "returns the new plugin source" do
        expect(@new_source).to be_a(Bundler::Plugin::API::Source)
      end

      it "passes the provided options to the new source" do
        expect(@new_source.options).to eq("uri" => "http://host/path.")
      end

      it "adds the source to the beginning of git_sources" do
        expect(source_list.plugin_sources.first).to equal(@new_source)
      end

      it "removes existing duplicates" do
        expect(source_list.plugin_sources.none? {|s| s.equal?(@duplicate) }).to be(true)
      end
    end
  end

  describe "cooldown conflicts between duplicate source declarations" do
    it "warns when a block source duplicates the global source with a different cooldown" do
      source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 7)
      ui = record_ui { source_list.add_rubygems_source("remotes" => ["https://rubygems.org"], "cooldown" => 0) }
      expect(ui.calls(:warn).map(&:size)).to eq([1])
      expect(ui.calls(:warn)[0][0]).to match(/declared more than once with different cooldown values \(`cooldown: 0` here, `cooldown: 7` previously\)/)
    end

    it "warns when a global source duplicates a block source with a different cooldown" do
      source_list.add_rubygems_source("remotes" => ["https://rubygems.org"], "cooldown" => 0)
      ui = record_ui { source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 7) }
      expect(ui.calls(:warn).map(&:size)).to eq([1])
      expect(ui.calls(:warn)[0][0]).to match(/declared more than once with different cooldown values \(`cooldown: 7` here, `cooldown: 0` previously\)/)
    end

    it "warns when a block source duplicates another block source with a different cooldown" do
      source_list.add_rubygems_source("remotes" => ["https://rubygems.org"], "cooldown" => 7)
      ui = record_ui { source_list.add_rubygems_source("remotes" => ["https://rubygems.org"], "cooldown" => 0) }
      expect(ui.calls(:warn).map(&:size)).to eq([1])
      expect(ui.calls(:warn)[0][0]).to match(/declared more than once with different cooldown values/)
    end

    it "warns when a global remote is declared again with a different cooldown" do
      source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 7)
      ui = record_ui { source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 0) }
      expect(ui.calls(:warn).map(&:size)).to eq([1])
      expect(ui.calls(:warn)[0][0]).to match(/declared more than once with different cooldown values/)
    end

    it "warns when a duplicate declaration adds a cooldown to a source declared without one" do
      source_list.add_global_rubygems_remote("https://rubygems.org")
      ui = record_ui { source_list.add_rubygems_source("remotes" => ["https://rubygems.org"], "cooldown" => 7) }
      expect(ui.calls(:warn).map(&:size)).to eq([1])
      expect(ui.calls(:warn)[0][0]).to match(/declared more than once with different cooldown values \(`cooldown: 7` here, no cooldown previously\)/)
    end

    it "does not warn when the duplicate declaration uses the same cooldown" do
      source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 7)
      ui = record_ui { source_list.add_rubygems_source("remotes" => ["https://rubygems.org"], "cooldown" => 7) }
      expect(ui.calls(:warn)).to be_empty
    end

    it "does not warn when the duplicate declaration has no cooldown" do
      source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 7)
      ui = record_ui { source_list.add_rubygems_source("remotes" => ["https://rubygems.org"]) }
      expect(ui.calls(:warn)).to be_empty
    end

    it "does not warn when different sources declare different cooldowns" do
      source_list.add_global_rubygems_remote("https://rubygems.org", cooldown: 7)
      ui = record_ui { source_list.add_rubygems_source("remotes" => ["https://other-rubygems.org"], "cooldown" => 0) }
      expect(ui.calls(:warn)).to be_empty
    end
  end

  describe "#all_sources" do
    it "includes the global rubygems source when rubygems sources have been added" do
      source_list.add_git_source("uri" => "git://host/path.git")
      source_list.add_rubygems_source("remotes" => ["https://rubygems.org"])
      source_list.add_path_source("path" => "/path/to/gem")
      source_list.add_plugin_source("new_source", "uri" => "https://some.url/a")

      expect(source_list.all_sources).to include global_rubygems_source
    end

    it "includes the global rubygems source when no rubygems sources have been added" do
      source_list.add_git_source("uri" => "git://host/path.git")
      source_list.add_path_source("path" => "/path/to/gem")
      source_list.add_plugin_source("new_source", "uri" => "https://some.url/a")

      expect(source_list.all_sources).to include global_rubygems_source
    end

    it "returns sources of the same type in the reverse order that they were added" do
      source_list.add_git_source("uri" => "git://third-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://fifth-rubygems.org"])
      source_list.add_path_source("path" => "/third/path/to/gem")
      source_list.add_plugin_source("new_source", "uri" => "https://some.url/b")
      source_list.add_rubygems_source("remotes" => ["https://fourth-rubygems.org"])
      source_list.add_path_source("path" => "/second/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://third-rubygems.org"])
      source_list.add_plugin_source("new_source", "uri" => "https://some.o.url/")
      source_list.add_git_source("uri" => "git://second-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://second-rubygems.org"])
      source_list.add_path_source("path" => "/first/path/to/gem")
      source_list.add_plugin_source("new_source", "uri" => "https://some.url/c")
      source_list.add_rubygems_source("remotes" => ["https://first-rubygems.org"])
      source_list.add_git_source("uri" => "git://first-git.org/path.git")

      expect(source_list.all_sources).to eq [
        Bundler::Source::Path.new("path" => "/first/path/to/gem"),
        Bundler::Source::Path.new("path" => "/second/path/to/gem"),
        Bundler::Source::Path.new("path" => "/third/path/to/gem"),
        Bundler::Source::Git.new("uri" => "git://first-git.org/path.git"),
        Bundler::Source::Git.new("uri" => "git://second-git.org/path.git"),
        Bundler::Source::Git.new("uri" => "git://third-git.org/path.git"),
        source_plugin.new("uri" => "https://some.url/c"),
        source_plugin.new("uri" => "https://some.o.url/"),
        source_plugin.new("uri" => "https://some.url/b"),
        Bundler::Source::Rubygems.new("remotes" => ["https://first-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://second-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://third-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://fourth-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://fifth-rubygems.org"]),
        global_rubygems_source,
        metadata_source,
      ]
    end
  end

  describe "#path_sources" do
    it "returns an empty array when no path sources have been added" do
      source_list.add_global_rubygems_remote("https://rubygems.org")
      source_list.add_git_source("uri" => "git://host/path.git")
      expect(source_list.path_sources).to be_empty
    end

    it "returns path sources in the reverse order that they were added" do
      source_list.add_git_source("uri" => "git://third-git.org/path.git")
      source_list.add_global_rubygems_remote("https://fifth-rubygems.org")
      source_list.add_path_source("path" => "/third/path/to/gem")
      source_list.add_global_rubygems_remote("https://fourth-rubygems.org")
      source_list.add_path_source("path" => "/second/path/to/gem")
      source_list.add_global_rubygems_remote("https://third-rubygems.org")
      source_list.add_git_source("uri" => "git://second-git.org/path.git")
      source_list.add_global_rubygems_remote("https://second-rubygems.org")
      source_list.add_path_source("path" => "/first/path/to/gem")
      source_list.add_global_rubygems_remote("https://first-rubygems.org")
      source_list.add_git_source("uri" => "git://first-git.org/path.git")

      expect(source_list.path_sources).to eq [
        Bundler::Source::Path.new("path" => "/first/path/to/gem"),
        Bundler::Source::Path.new("path" => "/second/path/to/gem"),
        Bundler::Source::Path.new("path" => "/third/path/to/gem"),
      ]
    end
  end

  describe "#git_sources" do
    it "returns an empty array when no git sources have been added" do
      source_list.add_global_rubygems_remote("https://rubygems.org")
      source_list.add_path_source("path" => "/path/to/gem")

      expect(source_list.git_sources).to be_empty
    end

    it "returns git sources in the reverse order that they were added" do
      source_list.add_git_source("uri" => "git://third-git.org/path.git")
      source_list.add_global_rubygems_remote("https://fifth-rubygems.org")
      source_list.add_path_source("path" => "/third/path/to/gem")
      source_list.add_global_rubygems_remote("https://fourth-rubygems.org")
      source_list.add_path_source("path" => "/second/path/to/gem")
      source_list.add_global_rubygems_remote("https://third-rubygems.org")
      source_list.add_git_source("uri" => "git://second-git.org/path.git")
      source_list.add_global_rubygems_remote("https://second-rubygems.org")
      source_list.add_path_source("path" => "/first/path/to/gem")
      source_list.add_global_rubygems_remote("https://first-rubygems.org")
      source_list.add_git_source("uri" => "git://first-git.org/path.git")

      expect(source_list.git_sources).to eq [
        Bundler::Source::Git.new("uri" => "git://first-git.org/path.git"),
        Bundler::Source::Git.new("uri" => "git://second-git.org/path.git"),
        Bundler::Source::Git.new("uri" => "git://third-git.org/path.git"),
      ]
    end
  end

  describe "#plugin_sources" do
    it "returns an empty array when no plugin sources have been added" do
      source_list.add_global_rubygems_remote("https://rubygems.org")
      source_list.add_path_source("path" => "/path/to/gem")

      expect(source_list.plugin_sources).to be_empty
    end

    it "returns plugin sources in the reverse order that they were added" do
      source_list.add_plugin_source("new_source", "uri" => "https://third-git.org/path.git")
      source_list.add_git_source("https://new-git.org")
      source_list.add_path_source("path" => "/third/path/to/gem")
      source_list.add_global_rubygems_remote("https://fourth-rubygems.org")
      source_list.add_path_source("path" => "/second/path/to/gem")
      source_list.add_global_rubygems_remote("https://third-rubygems.org")
      source_list.add_plugin_source("new_source", "uri" => "git://second-git.org/path.git")
      source_list.add_global_rubygems_remote("https://second-rubygems.org")
      source_list.add_path_source("path" => "/first/path/to/gem")
      source_list.add_global_rubygems_remote("https://first-rubygems.org")
      source_list.add_plugin_source("new_source", "uri" => "git://first-git.org/path.git")

      expect(source_list.plugin_sources).to eq [
        source_plugin.new("uri" => "git://first-git.org/path.git"),
        source_plugin.new("uri" => "git://second-git.org/path.git"),
        source_plugin.new("uri" => "https://third-git.org/path.git"),
      ]
    end
  end

  describe "#rubygems_sources" do
    it "includes the global rubygems source when rubygems sources have been added" do
      source_list.add_git_source("uri" => "git://host/path.git")
      source_list.add_rubygems_source("remotes" => ["https://rubygems.org"])
      source_list.add_path_source("path" => "/path/to/gem")

      expect(source_list.rubygems_sources).to include global_rubygems_source
    end

    it "returns only the global rubygems source when no rubygems sources have been added" do
      source_list.add_git_source("uri" => "git://host/path.git")
      source_list.add_path_source("path" => "/path/to/gem")

      expect(source_list.rubygems_sources).to eq [global_rubygems_source]
    end

    it "returns rubygems sources in the reverse order that they were added" do
      source_list.add_git_source("uri" => "git://third-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://fifth-rubygems.org"])
      source_list.add_path_source("path" => "/third/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://fourth-rubygems.org"])
      source_list.add_path_source("path" => "/second/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://third-rubygems.org"])
      source_list.add_git_source("uri" => "git://second-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://second-rubygems.org"])
      source_list.add_path_source("path" => "/first/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://first-rubygems.org"])
      source_list.add_git_source("uri" => "git://first-git.org/path.git")

      expect(source_list.rubygems_sources).to eq [
        Bundler::Source::Rubygems.new("remotes" => ["https://first-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://second-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://third-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://fourth-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://fifth-rubygems.org"]),
        global_rubygems_source,
      ]
    end
  end

  describe "#get" do
    context "when it includes an equal source" do
      let(:rubygems_source) { Bundler::Source::Rubygems.new("remotes" => ["https://rubygems.org"]) }
      before { @equal_source = source_list.add_global_rubygems_remote("https://rubygems.org") }

      it "returns the equal source" do
        expect(source_list.get(rubygems_source)).to be @equal_source
      end
    end

    context "when it does not include an equal source" do
      let(:path_source) { Bundler::Source::Path.new("path" => "/path/to/gem") }

      it "returns nil" do
        expect(source_list.get(path_source)).to be_nil
      end
    end
  end

  describe "#lock_sources" do
    before do
      source_list.add_git_source("uri" => "git://third-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://duplicate-rubygems.org"])
      source_list.add_plugin_source("new_source", "uri" => "https://third-bar.org/foo")
      source_list.add_path_source("path" => "/third/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://third-rubygems.org"])
      source_list.add_path_source("path" => "/second/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://second-rubygems.org"])
      source_list.add_git_source("uri" => "git://second-git.org/path.git")
      source_list.add_rubygems_source("remotes" => ["https://first-rubygems.org"])
      source_list.add_plugin_source("new_source", "uri" => "https://second-plugin.org/random")
      source_list.add_path_source("path" => "/first/path/to/gem")
      source_list.add_rubygems_source("remotes" => ["https://duplicate-rubygems.org"])
      source_list.add_git_source("uri" => "git://first-git.org/path.git")
    end

    it "returns all sources, without combining rubygems sources" do
      expect(source_list.lock_sources).to eq [
        Bundler::Source::Git.new("uri" => "git://first-git.org/path.git"),
        Bundler::Source::Git.new("uri" => "git://second-git.org/path.git"),
        Bundler::Source::Git.new("uri" => "git://third-git.org/path.git"),
        source_plugin.new("uri" => "https://second-plugin.org/random"),
        source_plugin.new("uri" => "https://third-bar.org/foo"),
        Bundler::Source::Path.new("path" => "/first/path/to/gem"),
        Bundler::Source::Path.new("path" => "/second/path/to/gem"),
        Bundler::Source::Path.new("path" => "/third/path/to/gem"),
        Bundler::Source::Rubygems.new,
        Bundler::Source::Rubygems.new("remotes" => ["https://duplicate-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://first-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://second-rubygems.org"]),
        Bundler::Source::Rubygems.new("remotes" => ["https://third-rubygems.org"]),
      ]
    end
  end

  describe "replace_sources!" do
    let(:existing_locked_source) { Bundler::Source::Path.new("path" => "/existing/path") }
    let(:removed_locked_source)  { Bundler::Source::Path.new("path" => "/removed/path") }

    let(:locked_sources) { [existing_locked_source, removed_locked_source] }

    before do
      @existing_source = source_list.add_path_source("path" => "/existing/path")
      @new_source = source_list.add_path_source("path" => "/new/path")
      source_list.replace_sources!(locked_sources)
    end

    it "maintains the order and number of sources" do
      expect(source_list.path_sources).to eq [@new_source, @existing_source]
    end

    it "retains the same instance of the new source" do
      expect(source_list.path_sources[0]).to be @new_source
    end

    it "replaces the instance of the existing source" do
      expect(source_list.path_sources[1]).to be existing_locked_source
    end
  end

  describe "switching all the sources" do
    let(:source_class) do
      Class.new(Bundler::Source) do
        def calls
          @calls ||= []
        end

        def cached!
          calls << :cached!
        end

        def remote!
          calls << :remote!
        end
      end
    end

    # A source of every kind that can be added to the list.
    let!(:sources) do
      [source_list.path_sources, source_list.git_sources, source_list.plugin_sources, source_list.non_global_rubygems_sources].map do |list|
        source_class.new.tap {|source| list << source }
      end
    end

    it "calls #cached! on all the sources" do
      source_list.cached!
      expect(sources.map(&:calls)).to eq([[:cached!]] * 4)
    end

    it "calls #remote! on all the sources" do
      source_list.remote!
      expect(sources.map(&:calls)).to eq([[:remote!]] * 4)
    end
  end

  describe "#clear_cache" do
    let(:rubygems_source) { source_list.add_rubygems_source("remotes" => ["https://rubygems.org"]) }

    it "makes all rubygems sources look for the installed gems again" do
      sources = [rubygems_source, source_list.global_rubygems_source]
      installed = -> { sources.map {|source| source.specs.search("myrack").map(&:full_name) } }
      source_list.local!
      expect(installed.call).to eq([[], []])

      system_gems "myrack-1.0.0"
      Gem::Specification.reset
      expect(installed.call).to eq([[], []])

      source_list.clear_cache
      expect(installed.call).to eq([["myrack-1.0.0"], ["myrack-1.0.0"]])
    end
  end

  describe "implicit_global_source?" do
    context "when a global rubygem source provided" do
      it "returns a falsy value" do
        source_list.add_global_rubygems_remote("https://rubygems.org")

        expect(source_list.implicit_global_source?).to be_falsey
      end
    end
    context "when no global rubygem source provided" do
      it "returns a truthy value" do
        expect(source_list.implicit_global_source?).to be_truthy
      end
    end
  end
end
