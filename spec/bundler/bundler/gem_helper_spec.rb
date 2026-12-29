# frozen_string_literal: true

require "rake"
require "bundler/gem_helper"

Bundler::TestCase.describe Bundler::GemHelper do
  let(:app_name) { "lorem__ipsum" }
  let(:app_path) { bundled_app app_name }
  let(:app_gemspec_path) { app_path.join("#{app_name}.gemspec") }

  before(:each) do
    bundle_config_global "gem.mit false"
    bundle_config_global "gem.test false"
    bundle_config_global "gem.coc false"
    bundle_config_global "gem.linter false"
    bundle_config_global "gem.ci false"
    bundle_config_global "gem.changelog false"
    git("config --global init.defaultBranch main")
    bundle "gem #{app_name}"
    prepare_gemspec(app_gemspec_path)
  end

  context "determining gemspec" do
    subject { Bundler::GemHelper.new(app_path) }

    context "fails" do
      it "when there is no gemspec" do
        FileUtils.rm app_gemspec_path
        expect { subject }.to raise_error(Exception, /Unable to determine name/)
      end

      it "when there are two gemspecs and the name isn't specified" do
        FileUtils.touch app_path.join("#{app_name}-2.gemspec")
        expect { subject }.to raise_error(Exception, /Unable to determine name/)
      end
    end

    context "interpolates the name" do
      it "when there is only one gemspec" do
        expect(subject.gemspec.name).to eq(app_name)
      end

      it "for a hidden gemspec" do
        FileUtils.mv app_gemspec_path, app_path.join(".gemspec")
        expect(subject.gemspec.name).to eq(app_name)
      end
    end

    it "handles namespaces and converts them to CamelCase" do
      bundle "gem #{app_name}-foo_bar"
      underscore_path = bundled_app "#{app_name}-foo_bar"

      lib = underscore_path.join("lib/#{app_name}/foo_bar.rb").read
      expect(lib).to include("module LoremIpsum")
      expect(lib).to include("module FooBar")
    end
  end

  context "gem management" do
    def build_message(name, version)
      "#{name} #{version} built to pkg/#{name}-#{version}.gem."
    end

    def checksum_message(name, version)
      "#{name} #{version} checksum written to checksums/#{name}-#{version}.gem.sha512."
    end

    def sha512_hexdigest(path)
      Digest::SHA512.file(path).hexdigest
    end

    # Makes the helper run +code+ for `gem push`, and the real `gem` otherwise.
    def fake_gem_push(code = "File.write(#{tmp("pushed").to_s.dump}, ARGV.join(\"\\n\"))")
      fake_gem = tmp("fake_gem.rb")
      fake_gem.write(<<~RUBY)
        if ARGV.first == "push"
          #{code}
        else
          require "rubygems/gem_runner"
          Gem::GemRunner.new.run(ARGV)
        end
      RUBY
      ENV["GEM_COMMAND"] = "#{Gem.ruby} #{fake_gem}"
    end

    # The arguments of the `gem push` that fake_gem_push has recorded.
    def pushed
      tmp("pushed").readlines(chomp: true)
    end

    subject! { Bundler::GemHelper.new(app_path) }
    let(:app_version) { "0.1.0" }
    let(:app_gem_dir) { app_path.join("pkg") }
    let(:app_gem_path) { app_gem_dir.join("#{app_name}-#{app_version}.gem") }
    let(:app_sha_path) { app_path.join("checksums", "#{app_name}-#{app_version}.gem.sha512") }
    let(:app_gemspec_content) { File.read(app_gemspec_path) }

    before(:each) do
      content = app_gemspec_content.gsub("TODO: ", "")
      content.sub!(/homepage\s+= ".*"/, 'homepage = ""')
      content.gsub!(/spec\.metadata.+\n/, "")
      File.open(app_gemspec_path, "w") {|file| file << content }
    end

    it "uses a shell UI for output" do
      expect(Bundler.ui).to be_a(Bundler::UI::Shell)
    end

    describe "#install" do
      let!(:rake_application) { Rake.application }

      before(:each) do
        Rake.application = Rake::Application.new
      end

      after(:each) do
        Rake.application = rake_application
      end

      context "defines Rake tasks" do
        let(:task_names) do
          %w[build install release release:guard_clean
             release:source_control_push release:rubygem_push]
        end

        context "before installation" do
          it "raises an error with appropriate message" do
            task_names.each do |name|
              skip "Rake::FileTask '#{name}' exists" if File.exist?(name)
              expect { Rake.application[name] }.
                to raise_error(Exception, /^Don't know how to build task '#{name}'/)
            end
          end
        end

        context "after installation" do
          before do
            subject.install
          end

          it "adds Rake tasks successfully" do
            task_names.each do |name|
              expect { Rake.application[name] }.not_to raise_error
              expect(Rake.application[name]).to be_instance_of Rake::Task
            end
          end

          it "provides a way to access the gemspec object" do
            expect(subject.gemspec.name).to eq(app_name)
          end
        end
      end
    end

    describe "#build_gem" do
      context "when build failed" do
        it "raises an error with appropriate message" do
          # break the gemspec by adding back the TODOs
          File.open(app_gemspec_path, "w") {|file| file << app_gemspec_content }
          expect { subject.build_gem }.to raise_error(Exception, /TODO/)
        end
      end

      context "when build was successful" do
        it "creates .gem file" do
          ui = record_ui { subject.build_gem }
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)]])
          expect(app_gem_path).to exist
        end
      end

      context "when building in the current working directory" do
        it "creates .gem file" do
          ui = record_ui do
            Dir.chdir app_path do
              Bundler::GemHelper.new.build_gem
            end
          end
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)]])
          expect(app_gem_path).to exist
        end
      end

      context "when building in a location relative to the current working directory" do
        it "creates .gem file" do
          ui = record_ui do
            Dir.chdir File.dirname(app_path) do
              Bundler::GemHelper.new(File.basename(app_path)).build_gem
            end
          end
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)]])
          expect(app_gem_path).to exist
        end
      end
    end

    describe "#build_checksum" do
      it "calculates SHA512 of the content" do
        FileUtils.mkdir_p(app_gem_dir)
        File.write(app_gem_path, "")
        ui = record_ui { subject.build_checksum(app_gem_path) }
        expect(ui.calls(:confirm)).to eq([[checksum_message(app_name, app_version)]])
        expect(File.read(app_sha_path).chomp).to eq(Digest::SHA512.hexdigest(""))
      end

      context "when build was successful" do
        it "creates .sha512 file" do
          ui = record_ui { subject.build_checksum }
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], [checksum_message(app_name, app_version)]])
          expect(app_sha_path).to exist
          expect(File.read(app_sha_path).chomp).to eq(sha512_hexdigest(app_gem_path))
        end
      end
      context "when building in the current working directory" do
        it "creates a .sha512 file" do
          ui = record_ui do
            Dir.chdir app_path do
              Bundler::GemHelper.new.build_checksum
            end
          end
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], [checksum_message(app_name, app_version)]])
          expect(app_sha_path).to exist
          expect(File.read(app_sha_path).chomp).to eq(sha512_hexdigest(app_gem_path))
        end
      end
      context "when building in a location relative to the current working directory" do
        it "creates a .sha512 file" do
          ui = record_ui do
            Dir.chdir File.dirname(app_path) do
              Bundler::GemHelper.new(File.basename(app_path)).build_checksum
            end
          end
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], [checksum_message(app_name, app_version)]])
          expect(app_sha_path).to exist
          expect(File.read(app_sha_path).chomp).to eq(sha512_hexdigest(app_gem_path))
        end
      end
    end

    describe "#install_gem" do
      context "when installation was successful" do
        it "gem is installed" do
          ui = record_ui { subject.install_gem(nil, :local) }
          expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], ["#{app_name} (#{app_version}) installed."]])
          expect(app_gem_path).to exist
          installed_gems_list
          expect(out).to include("#{app_name} (#{app_version})")
        end
      end

      context "when installation fails" do
        it "raises an error with appropriate message" do
          # create empty gem file in order to simulate install failure
          FileUtils.mkdir_p(app_gem_dir)
          FileUtils.touch app_gem_path
          expect { subject.install_gem(app_gem_path) }.to raise_error(Exception, /Running `#{gem_bin} install #{app_gem_path}` failed/)
        end
      end
    end

    describe "rake release" do
      let!(:rake_application) { Rake.application }

      before(:each) do
        Rake.application = Rake::Application.new
        subject.install
      end

      after(:each) do
        Rake.application = rake_application
      end

      before do
        git("init", app_path)
        git("config user.email \"you@example.com\"", app_path)
        git("config user.name \"name\"", app_path)
        git("config commit.gpgsign false", app_path)
        git("config push.default simple", app_path)
      end

      context "fails" do
        it "when there are unstaged files" do
          expect { Rake.application["release"].invoke }.
            to raise_error(Exception, "There are files that need to be committed first.")
        end

        it "when there are uncommitted files" do
          git("add .", app_path)
          expect { Rake.application["release"].invoke }.
            to raise_error(Exception, "There are files that need to be committed first.")
        end

        it "when there is no git remote" do
          git("commit -a -m \"initial commit\"", app_path)
          expect { Rake.application["release"].invoke }.to raise_error(RuntimeError)
        end
      end

      context "succeeds" do
        let(:repo) { build_git("foo", bare: true) }

        before do
          git("remote add origin #{repo.path}", app_path)
          git('commit -a -m "initial commit"', app_path)
        end

        context "on releasing" do
          let(:release_messages) do
            [
              [build_message(app_name, app_version)],
              ["Tagged v#{app_version}."],
              ["Pushed git commits and release tag."],
              ["Pushed #{app_name} #{app_version} to http://example.org"],
            ]
          end
          let(:push_arguments) { ["push", app_gem_path.to_s, "--host", "http://example.org"] }

          before do
            git("push -u origin main", app_path)
          end

          it "calls rubygem_push with proper arguments" do
            fake_gem_push

            ui = record_ui { Rake.application["release"].invoke }
            expect(ui.calls(:confirm)).to eq(release_messages)
            expect(pushed).to eq(push_arguments)
          end

          it "uses Kernel.system" do
            fake_gem_push "puts ARGV"

            # The output of `gem push` can be a prompt, so it must reach the
            # stdout of this process
            ui = nil
            stdout = $stdout.dup
            File.open(tmp("stdout"), "w") do |file|
              $stdout.reopen(file)
              ui = record_ui { Rake.application["release"].invoke }
            ensure
              $stdout.reopen(stdout)
            end

            expect(ui.calls(:confirm)).to eq(release_messages)
            expect(tmp("stdout").readlines(chomp: true)).to eq(push_arguments)
          end

          it "also works when releasing from an ambiguous reference" do
            # Create a branch with the same name as the tag
            git("checkout -b v#{app_version}", app_path)
            git("push -u origin v#{app_version}", app_path)

            fake_gem_push

            ui = record_ui { Rake.application["release"].invoke }
            expect(ui.calls(:confirm)).to eq(release_messages)
            expect(pushed).to eq(push_arguments)
          end

          it "also works with releasing from a branch not yet pushed" do
            git("checkout -b module_function", app_path)

            fake_gem_push

            ui = record_ui { Rake.application["release"].invoke }
            expect(ui.calls(:confirm)).to eq(release_messages)
            expect(pushed).to eq(push_arguments)
          end
        end

        context "on releasing with a custom tag prefix" do
          before do
            Bundler::GemHelper.tag_prefix = "foo-"
            git("push -u origin main", app_path)
            fake_gem_push
          end

          it "prepends the custom prefix to the tag" do
            ui = record_ui { Rake.application["release"].invoke }
            expect(ui.calls(:confirm)).to eq([
              [build_message(app_name, app_version)],
              ["Tagged foo-v#{app_version}."],
              ["Pushed git commits and release tag."],
              ["Pushed #{app_name} #{app_version} to http://example.org"],
            ])
            expect(pushed).to eq(["push", app_gem_path.to_s, "--host", "http://example.org"])
          end
        end

        it "even if tag already exists" do
          fake_gem_push

          git("tag -a -m \"Version #{app_version}\" v#{app_version}", app_path)

          ui = record_ui { Rake.application["release"].invoke }
          expect(ui.calls(:confirm)).to eq([
            [build_message(app_name, app_version)],
            ["Tag v#{app_version} has already been created."],
            ["Pushed #{app_name} #{app_version} to http://example.org"],
          ])
          expect(pushed).to eq(["push", app_gem_path.to_s, "--host", "http://example.org"])
        end
      end
    end

    describe "release:rubygem_push" do
      let!(:rake_application) { Rake.application }

      before(:each) do
        Rake.application = Rake::Application.new
        subject.install
        fake_gem_push
      end

      after(:each) do
        Rake.application = rake_application
      end

      before do
        git("init", app_path)
        git("config user.email \"you@example.com\"", app_path)
        git("config user.name \"name\"", app_path)
        git("config push.gpgsign simple", app_path)
      end

      describe "success messaging" do
        context "No allowed_push_host set" do
          before do
            subject.gemspec.metadata = {}
          end

          around do |example|
            orig_host = ENV["RUBYGEMS_HOST"]
            ENV["RUBYGEMS_HOST"] = rubygems_host_env

            example.run

            ENV["RUBYGEMS_HOST"] = orig_host
          end

          context "RUBYGEMS_HOST env var is set" do
            let(:rubygems_host_env) { "https://custom.env.gemhost.com" }

            it "should report successful push to the host from the environment" do
              ui = record_ui { Rake.application["release:rubygem_push"].invoke }
              expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], ["Pushed #{app_name} #{app_version} to #{rubygems_host_env}"]])
            end
          end

          context "RUBYGEMS_HOST env var is not set" do
            let(:rubygems_host_env) { nil }

            it "should report successful push to rubygems.org" do
              ui = record_ui { Rake.application["release:rubygem_push"].invoke }
              expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], ["Pushed #{app_name} #{app_version} to rubygems.org"]])
            end
          end

          context "RUBYGEMS_HOST env var is an empty string" do
            let(:rubygems_host_env) { "" }

            it "should report successful push to rubygems.org" do
              ui = record_ui { Rake.application["release:rubygem_push"].invoke }
              expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], ["Pushed #{app_name} #{app_version} to rubygems.org"]])
            end
          end
        end

        context "allowed_push_host set in gemspec" do
          before do
            subject.gemspec.metadata = { "allowed_push_host" => "https://my.gemhost.com" }
          end

          it "should report successful push to the allowed gem host" do
            ui = record_ui { Rake.application["release:rubygem_push"].invoke }
            expect(ui.calls(:confirm)).to eq([[build_message(app_name, app_version)], ["Pushed #{app_name} #{app_version} to https://my.gemhost.com"]])
          end
        end
      end
    end
  end
end
