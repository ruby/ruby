# frozen_string_literal: true

Bundler::TestCase.describe "post bundle message" do
  before :each do
    gemfile <<-G
      source "https://gem.repo1"
      gem "myrack"
      gem "activesupport", "2.3.5", :group => [:emo, :test]
      group :test do
        gem "rspec"
      end
      gem "myrack-obama", :group => :obama
    G
  end

  let(:bundle_path)                { "./.bundle" }
  let(:bundle_show_system_message) { "Use `bundle info [gemname]` to see where a bundled gem is installed." }
  let(:bundle_show_path_message)   { "Bundled gems are installed into `#{bundle_path}`" }
  let(:bundle_complete_message)    { "Bundle complete!" }
  let(:bundle_updated_message)     { "Bundle updated!" }
  let(:installed_gems_stats)       { "4 Gemfile dependencies, 4 gems now installed." }

  def without_groups_line
    out.lines(chomp: true).find {|line| line.start_with?("Gems in the ") }
  end

  describe "when installing to system gems" do
    before do
      bundle_config "path.system true"
    end

    it "shows proper messages according to the configured groups" do
      bundle :install
      expect(out).to include(bundle_show_system_message)
      expect(out).not_to include("Gems in the group")
      expect(out).to include(bundle_complete_message)
      expect(out).to include(installed_gems_stats)

      bundle_config "without emo"
      bundle :install
      expect(out).to include(bundle_show_system_message)
      expect(without_groups_line).to eq("Gems in the group 'emo' were not installed, except for 'activesupport' because it is also part of the non-excluded group 'test'.")
      expect(out).to include(bundle_complete_message)
      expect(out).to include(installed_gems_stats)

      bundle_config "without emo test"
      bundle :install
      expect(out).to include(bundle_show_system_message)
      expect(without_groups_line).to eq("Gems in the groups 'emo' and 'test' were not installed.")
      expect(out).to include(bundle_complete_message)
      expect(out).to include("4 Gemfile dependencies, 2 gems now installed.")

      bundle_config "without emo obama test"
      bundle :install
      expect(out).to include(bundle_show_system_message)
      expect(without_groups_line).to eq("Gems in the groups 'emo', 'obama' and 'test' were not installed.")
      expect(out).to include(bundle_complete_message)
      expect(out).to include("4 Gemfile dependencies, 1 gem now installed.")
    end

    describe "when gems in excluded groups are also part of non-excluded groups" do
      before do
        gemfile <<-G
          source "https://gem.repo1"
          gem "myrack"
          gem "activesupport", "2.3.5", :group => [:emo, :obama, :test]
          gem "myrack-obama", :group => [:obama, :test]
        G
      end

      it "lists the gems installed anyway and the non-excluded groups they belong to" do
        bundle_config "without emo"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'emo' were not installed, except for 'activesupport' because it is also part of the non-excluded groups 'obama' and 'test'.")
      end

      it "lists several gems when several of them are installed anyway" do
        bundle_config "without emo obama"
        bundle :install
        expect(without_groups_line).to eq("Gems in the groups 'emo' and 'obama' were not installed, except for 'activesupport' and 'myrack-obama' because they are also part of the non-excluded group 'test'.")
      end

      it "names the non-excluded groups of each gem installed anyway" do
        gemfile <<-G
          source "https://gem.repo1"
          gem "myrack"
          gem "activesupport", "2.3.5", :group => [:emo, :test]
          gem "myrack-obama", :group => [:emo, :obama]
        G
        bundle_config "without emo"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'emo' were not installed, except for 'activesupport' because it is also part of the non-excluded group 'test', and 'myrack-obama' because it is also part of the non-excluded group 'obama'.")
      end

      it "lists a gem declared separately in an excluded and a non-excluded group" do
        gemfile <<-G
          source "https://gem.repo1"
          gem "myrack"
          group :emo do
            gem "activesupport", "2.3.5"
          end
          group :test do
            gem "activesupport", "2.3.5"
          end
        G
        bundle_config "without emo"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'emo' were not installed, except for 'activesupport' because it is also part of the non-excluded group 'test'.")
      end

      it "does not list gems whose other groups are not selected" do
        gemfile <<-G
          source "https://gem.repo1"
          gem "myrack"
          gem "activesupport", "2.3.5", :group => [:emo, :debugging]
          gem "myrack-obama", :group => [:emo, :test]
          group :debugging, :optional => true do
            gem "thin"
          end
        G
        bundle_config "without emo"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'emo' were not installed, except for 'myrack-obama' because it is also part of the non-excluded group 'test'.")
        expect(the_bundle).not_to include_gems "activesupport 2.3.5"

        bundle_config "only default"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'emo' were not installed.")
        expect(the_bundle).not_to include_gems "myrack-obama 1.0"
      end

      it "does not list gems skipped by install_if, env or platforms" do
        gemfile <<-G
          source "https://gem.repo1"
          gem "myrack"
          gem "activesupport", "2.3.5", :group => [:emo, :test], :install_if => false
          gem "rspec", :group => [:emo, :test], :platforms => :#{not_local_tag}
          env "BUNDLER_SPEC_UNSET_VARIABLE" do
            gem "myrack-obama", :group => [:emo, :test]
          end
        G
        bundle_config "without emo"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'emo' were not installed.")
      end

      it "does not mention groups selected again by with" do
        bundle_config "without emo"
        bundle_config "with emo"
        bundle :install
        expect(without_groups_line).to be_nil

        bundle_config "without emo obama"
        bundle :install
        expect(without_groups_line).to eq("Gems in the group 'obama' were not installed, except for 'activesupport' because it is also part of the non-excluded groups 'emo' and 'test', and 'myrack-obama' because it is also part of the non-excluded group 'test'.")
      end
    end

    describe "for second bundle install run" do
      it "without any options" do
        2.times { bundle :install }
        expect(out).to include(bundle_show_system_message)
        expect(out).to_not include("Gems in the groups")
        expect(out).to include(bundle_complete_message)
        expect(out).to include(installed_gems_stats)
      end
    end
  end

  describe "with `path` configured" do
    let(:bundle_path) { "./vendor" }

    it "shows proper messages according to the configured groups" do
      bundle_config "path vendor"
      bundle :install
      expect(out).to include(bundle_show_path_message)
      expect(out).to_not include("Gems in the group")
      expect(out).to include(bundle_complete_message)

      bundle_config "path vendor"
      bundle_config "without emo"
      bundle :install
      expect(out).to include(bundle_show_path_message)
      expect(without_groups_line).to eq("Gems in the group 'emo' were not installed, except for 'activesupport' because it is also part of the non-excluded group 'test'.")
      expect(out).to include(bundle_complete_message)

      bundle_config "path vendor"
      bundle_config "without emo test"
      bundle :install
      expect(out).to include(bundle_show_path_message)
      expect(without_groups_line).to eq("Gems in the groups 'emo' and 'test' were not installed.")
      expect(out).to include(bundle_complete_message)

      bundle_config "path vendor"
      bundle_config "without emo obama test"
      bundle :install
      expect(out).to include(bundle_show_path_message)
      expect(without_groups_line).to eq("Gems in the groups 'emo', 'obama' and 'test' were not installed.")
      expect(out).to include(bundle_complete_message)
    end
  end

  describe "with an absolute `path` inside the cwd configured" do
    let(:bundle_path) { bundled_app("cache") }

    it "shows proper messages according to the configured groups" do
      bundle_config "path #{bundle_path}"
      bundle :install
      expect(out).to include("Bundled gems are installed into `./cache`")
      expect(out).to_not include("Gems in the group")
      expect(out).to include(bundle_complete_message)
    end
  end

  describe "with `path` configured to an absolute path outside the cwd" do
    let(:bundle_path) { tmp("not_bundled_app") }

    it "shows proper messages according to the configured groups" do
      bundle_config "path #{bundle_path}"
      bundle :install
      expect(out).to include("Bundled gems are installed into `#{tmp("not_bundled_app")}`")
      expect(out).to_not include("Gems in the group")
      expect(out).to include(bundle_complete_message)
    end
  end

  describe "with misspelled or non-existent gem name" do
    before do
      bundle_config "force_ruby_platform true"
    end

    it "should report a helpful error message" do
      install_gemfile <<-G, raise_on_error: false
        source "https://gem.repo1"
        gem "myrack"
        gem "not-a-gem", :group => :development
      G
      expect(err).to include <<~EOS.strip
        Could not find gem 'not-a-gem' in rubygems repository https://gem.repo1/ or installed locally.
      EOS
    end

    it "should report a helpful error message with reference to cache if available" do
      install_gemfile <<-G
        source "https://gem.repo1"
        gem "myrack"
      G
      bundle :cache
      expect(bundled_app("vendor/cache/myrack-1.0.0.gem")).to exist
      install_gemfile <<-G, raise_on_error: false
        source "https://gem.repo1"
        gem "myrack"
        gem "not-a-gem", :group => :development
      G
      expect(err).to include("Could not find gem 'not-a-gem' in").
        and include("or in gems cached in vendor/cache.")
    end
  end

  describe "for bundle update" do
    it "shows proper messages according to the configured groups" do
      bundle :update, all: true
      expect(out).not_to include("Gems in the groups")
      expect(out).to include(bundle_updated_message)

      bundle_config "without emo"
      bundle :install
      bundle :update, all: true
      expect(without_groups_line).to eq("Gems in the group 'emo' were not updated, except for 'activesupport' because it is also part of the non-excluded group 'test'.")
      expect(out).to include(bundle_updated_message)

      bundle_config "without emo test"
      bundle :install
      bundle :update, all: true
      expect(without_groups_line).to eq("Gems in the groups 'emo' and 'test' were not updated.")
      expect(out).to include(bundle_updated_message)

      bundle_config "without emo obama test"
      bundle :install
      bundle :update, all: true
      expect(without_groups_line).to eq("Gems in the groups 'emo', 'obama' and 'test' were not updated.")
      expect(out).to include(bundle_updated_message)
    end
  end
end
