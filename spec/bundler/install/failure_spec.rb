# frozen_string_literal: true

Bundler::TestCase.describe "bundle install" do
  context "installing a gem fails" do
    it "prints out why that gem was being installed and the underlying error" do
      build_repo2 do
        build_gem "activesupport", "2.3.2" do |s|
          s.extensions << "Rakefile"
          s.write "Rakefile", <<-RUBY
            task :default do
              abort "make installing activesupport-2.3.2 fail"
            end
          RUBY
        end
      end

      install_gemfile <<-G, raise_on_error: false
        source "https://gem.repo2"
        gem "rails"
      G
      expect(err).to start_with("Gem::Ext::BuildError: ERROR: Failed to build gem native extension.")
      expect(err).to end_with(<<-M.strip)
An error occurred while installing activesupport (2.3.2), and Bundler cannot continue.

In Gemfile:
  rails was resolved to 2.3.2, which depends on
    actionmailer was resolved to 2.3.2, which depends on
      activesupport
                     M
    end

    it "removes the oldest gems left behind by failed extension builds", rubygems: ">= 4.2.0.dev" do
      build_repo2 do
        %w[1.0 2.0 3.0 4.0].each do |version|
          build_gem "broken", version do |s|
            s.extensions << "Rakefile"
            s.write "Rakefile", "task(:default) { abort 'broken' }"
          end
        end
      end

      %w[1.0 2.0 3.0 4.0].each do |version|
        install_gemfile <<-G, raise_on_error: false
          source "https://gem.repo2"
          gem "rake"
          gem "broken", "#{version}"
        G

        expect(err).to include("Failed to build gem native extension")
        expect(err).to match(/^broken$/)
      end

      expect(out).to include("Removed the files that an earlier failed build of broken-1.0 left in")
      expect(default_bundle_path("gems/broken-1.0")).not_to exist
      expect(default_bundle_path("gems/broken-2.0")).to exist
      expect(default_bundle_path("gems/broken-4.0")).to exist
    end

    it "keeps the gem in the error when other extension builds fail after it", rubygems: ">= 4.2.0.dev" do
      names = %w[a b c d e f]
      build_repo2 do
        names.each do |name|
          build_gem name, "1.0" do |s|
            s.extensions << "Rakefile"
            s.write "Rakefile", "task(:default) { sleep #{name == "a" ? 0 : 1}; abort 'broken' }"
          end
        end
      end

      install_gemfile <<-G, raise_on_error: false, jobs: 6
        source "https://gem.repo2"
        gem "rake"
        #{names.map {|name| "gem '#{name}'" }.join("\n")}
      G

      expect(err).to match(/^broken$/)
      reported = err.scan(/Gem files will remain installed in (\S+) for inspection/).flatten
      expect(reported).not_to be_empty
      reported.each {|dir| expect(Pathname.new(dir)).to exist }
    end

    context "because the downloaded .gem was invalid" do
      before do
        build_repo4 do
          build_gem "a"
        end

        gem_repo4("gems", "a-1.0.gem").open("w") {|f| f << "<html></html>" }
      end

      it "removes the downloaded .gem" do
        install_gemfile <<-G, raise_on_error: false
          source "https://gem.repo4"
          gem "a"
        G

        expect(default_bundle_path("cache", "a-1.0.gem")).not_to exist
      end
    end
  end

  context "when lockfile dependencies don't match the gemspec" do
    before do
      build_repo4 do
        build_gem "myrack", "1.0.0" do |s|
          s.add_dependency "myrack-test", "~> 1.0"
        end

        build_gem "myrack-test", "1.0.0"
      end

      gemfile <<-G
        source "https://gem.repo4"
        gem "myrack"
      G

      # First install to generate lockfile
      bundle :install

      # Manually edit lockfile to have incorrect dependencies
      lockfile_content = File.read(bundled_app_lock)
      # Remove the myrack-test dependency from myrack
      lockfile_content.gsub!(/^    myrack \(1\.0\.0\)\n      myrack-test \(~> 1\.0\)\n/, "    myrack (1.0.0)\n")
      File.write(bundled_app_lock, lockfile_content)
    end

    it "reports the mismatch with detailed information" do
      bundle :install, raise_on_error: false, env: { "BUNDLE_FROZEN" => "true" }

      expect(err).to include("Bundler found incorrect dependencies in the lockfile for myrack-1.0.0")
      expect(err).to include("myrack-test: gemspec specifies ~> 1.0, not in lockfile")
      expect(err).to include("Please run `bundle install` to regenerate the lockfile.")
    end
  end
end
