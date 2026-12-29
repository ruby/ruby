# frozen_string_literal: true

require_relative "the_bundle"
require_relative "path"
require_relative "options"
require_relative "subprocess"

module Spec
  module Helpers
    include Spec::Path
    include Spec::Options
    include Spec::Subprocess

    def self.extended(mod)
      mod.extend Spec::Path
      mod.extend Spec::Options
      mod.extend Spec::Subprocess
    end

    def reset!
      Dir.glob("#{tmp}/{gems/*,*}", File::FNM_DOTMATCH).each do |dir|
        next if %w[base base_system remote1 rubocop standard gems rubygems . ..].include?(File.basename(dir))
        FileUtils.rm_r(dir)
      end
      FileUtils.mkdir_p(home)
      FileUtils.mkdir_p(tmpdir)
      Bundler.reset!
      Bundler::Source::Git::GitProxy.reset
      Gem.configuration = nil
      Gem.clear_paths
    end

    def the_bundle
      TheBundle.new
    end

    MAJOR_DEPRECATION = /^\[DEPRECATED\]\s*/

    def err_without_deprecations
      err.gsub(/#{MAJOR_DEPRECATION}.+[\n]?/, "")
    end

    def deprecations
      err.split("\n").filter_map {|l| l.sub(MAJOR_DEPRECATION, "") if l.match?(MAJOR_DEPRECATION) }
    end

    def run(cmd, *args)
      opts = args.last.is_a?(Hash) ? args.pop : {}
      groups = args.map(&:inspect).join(", ")
      setup = "require 'bundler' ; Bundler.ui.silence { Bundler.setup(#{groups}) }"
      ruby([setup, cmd].join(" ; "), opts)
    end

    def load_error_run(ruby, name, *args)
      cmd = <<-RUBY
        begin
          #{ruby}
        rescue LoadError => e
          warn e.message if e.message.include?("-- #{name}")
        end
      RUBY
      opts = args.last.is_a?(Hash) ? args.pop : {}
      args += [opts]
      run(cmd, *args)
    end

    def in_bundled_app(cmd, options = {})
      sys_exec(cmd, dir: bundled_app, raise_on_error: options[:raise_on_error])
    end

    def bundle(cmd, options = {}, &block)
      bundle_bin = options.delete(:bundle_bin)
      bundle_bin ||= installed_bindir.join("bundle")

      env = options.delete(:env) || {}

      requires = options.delete(:requires) || []

      dir = options.delete(:dir) || bundled_app
      custom_load_path = options.delete(:load_path)

      load_path = []
      load_path << custom_load_path if custom_load_path

      build_env_options = { load_path: load_path, requires: requires, env: env }
      build_env_options.merge!(artifice: options.delete(:artifice)) if options.key?(:artifice) || cmd.start_with?("exec")

      match_source(cmd)

      env = build_env(build_env_options)

      raise_on_error = options.delete(:raise_on_error)

      args = options.map do |k, v|
        case v
        when true
          " --#{k}"
        when false
          " --no-#{k}"
        else
          " --#{k} #{v}"
        end
      end.join

      cmd = "#{Gem.ruby} #{bundle_bin} #{cmd}#{args}"
      sys_exec(cmd, { env: env, dir: dir, raise_on_error: raise_on_error }, &block)
    end

    def main_source(dir)
      gemfile = File.expand_path("Gemfile", dir)
      return unless File.exist?(gemfile)

      match = File.readlines(gemfile).first.match(/source ["'](?<source>[^"']+)["']/)
      return unless match

      match[:source]
    end

    def bundler(cmd, options = {})
      options[:bundle_bin] = system_gem_path("bin/bundler")
      bundle(cmd, options)
    end

    def ruby(ruby, options = {})
      env = build_env({ artifice: nil }.merge(options))
      escaped_ruby = ruby.shellescape
      options[:env] = env if env
      options[:dir] ||= bundled_app
      sys_exec(%(#{Gem.ruby} -w -e #{escaped_ruby}), options)
    end

    def load_error_ruby(ruby, name, opts = {})
      ruby(<<-R)
        begin
          #{ruby}
        rescue LoadError => e
          warn e.message if e.message.include?("-- #{name}")
        end
      R
    end

    def build_env(options = {})
      env = options.delete(:env) || {}
      libs = options.delete(:load_path) || []
      env["RUBYOPT"] = opt_add("-I#{libs.join(File::PATH_SEPARATOR)}", env["RUBYOPT"]) if libs.any?

      current_example = ExampleGroup.current_example

      main_source = @gemfile_source if defined?(@gemfile_source)
      compact_index_main_source = main_source&.start_with?("https://gem.repo", "https://gems.security")

      requires = options.delete(:requires) || []
      requires << hax

      artifice = options.delete(:artifice) do
        if current_example && current_example.metadata[:realworld]
          "vcr"
        elsif compact_index_main_source
          env["BUNDLER_SPEC_GEM_REPO"] ||=
            case main_source
            when "https://gem.repo1" then gem_repo1.to_s
            when "https://gem.repo2" then gem_repo2.to_s
            when "https://gem.repo3" then gem_repo3.to_s
            when "https://gem.repo4" then gem_repo4.to_s
            when "https://gems.security" then security_repo.to_s
            end

          "compact_index"
        else
          "fail"
        end
      end
      if artifice
        requires << "#{Path.spec_dir}/support/artifice/#{artifice}.rb"
      end

      requires.each {|r| env["RUBYOPT"] = opt_add("-r#{r}", env["RUBYOPT"]) }

      env
    end

    def gembin(cmd, options = {})
      cmd = bundled_app("bin/#{cmd}") unless cmd.to_s.include?("/")
      sys_exec(cmd.to_s, options)
    end

    # The RubyGems version that processes spawned by specs run. Under
    # RGV=system it's the system RubyGems, which is older than the one loaded
    # in the current process.
    def exercised_rubygems_version
      @exercised_rubygems_version ||= Gem::Version.new(ENV["BUNDLER_SPEC_SYSTEM_RUBYGEMS_VERSION"] || Gem::VERSION)
    end

    def sys_exec(cmd, options = {}, &block)
      env = options[:env] || {}
      rubygems_lib = ENV["BUNDLER_SPEC_RUBYGEMS_LIB"]
      if ENV["RGV"] == "system" || rubygems_lib
        # Spawned processes must boot system RubyGems untouched, so don't make
        # them switch, and drop the load path override the harness runs with.
        env["RUBYOPT"] = opt_remove("-I#{source_lib_dir}", opt_add(env["RUBYOPT"] || "", ENV["RUBYOPT"]))
        env["RUBYOPT"] = opt_add("-I#{spec_dir}/support/tagged_rubygems", env["RUBYOPT"]) if rubygems_lib
      else
        env["RUBYOPT"] = opt_add(opt_add("-r#{spec_dir}/support/switch_rubygems.rb", env["RUBYOPT"]), ENV["RUBYOPT"])
      end
      options[:env] = env

      sh(cmd, options, &block)
    end

    def bundle_config(config = nil, path = bundled_app(".bundle/config"))
      if config.is_a?(String)
        key, value = config.split(" ", 2)
        config = { Bundler::Settings.key_for(key) => value }
      end

      current = File.exist?(path) ? Psych.load_file(path) : {}
      return current unless config

      current = {} if current.empty?

      FileUtils.mkdir_p(File.dirname(path))

      new_config = current.merge(config).compact

      File.open(path, "w+") do |f|
        f.puts new_config.to_yaml
      end

      new_config
    end

    def bundle_config_global(config = nil)
      bundle_config(config, home(".bundle/config"))
    end

    # Loads +content+ as the gemrc of the test process until the example ends.
    def gemrc(content)
      path = home(".gemrc")
      File.write(path, content)
      Gem.configuration = Gem::ConfigFile.new(["--config-file", path.to_s])
    end

    def create_file(path, contents = "")
      contents = strip_whitespace(contents)
      path = Pathname.new(path).expand_path(bundled_app) unless path.is_a?(Pathname)
      path.dirname.mkpath
      path.write(contents)

      # if the file is a script, create respective bat file on Windows
      if contents.start_with?("#!")
        path.chmod(0o755)
        if Gem.win_platform?
          path.sub_ext(".bat").write <<~SCRIPT
            @ECHO OFF
            @"ruby.exe" "%~dpn0" %*
          SCRIPT
        end
      end
    end

    def gemfile(*args)
      contents = args.pop

      if contents.nil?
        read_gemfile
      else
        match_source(contents)
        create_file(args.pop || "Gemfile", contents)
      end
    end

    def lockfile(*args)
      contents = args.pop

      if contents.nil?
        read_lockfile
      else
        create_file(args.pop || "Gemfile.lock", contents)
      end
    end

    def read_gemfile(file = "Gemfile")
      read_bundled_app_file(file)
    end

    def read_lockfile(file = "Gemfile.lock")
      read_bundled_app_file(file)
    end

    def read_bundled_app_file(file)
      bundled_app(file).read
    end

    def strip_whitespace(str)
      # Trim the leading spaces
      spaces = str[/\A\s+/, 0] || ""
      str.gsub(/^#{spaces}/, "")
    end

    def install_gemfile(*args)
      opts = args.last.is_a?(Hash) ? args.pop : {}
      gemfile(*args)
      bundle :install, opts
    end

    def lock_gemfile(*args)
      gemfile(*args)
      opts = args.last.is_a?(Hash) ? args.last : {}
      bundle :lock, opts
    end

    def system_gems(*gems)
      gems = gems.flatten
      options = gems.last.is_a?(Hash) ? gems.pop : {}
      install_dir = options.fetch(:path, system_gem_path)
      default = options.fetch(:default, false)
      gems.each do |g|
        gem_name = g.to_s
        bundler = gem_name.match(/\Abundler-(?<version>.*)\z/)

        if bundler
          with_built_bundler(bundler[:version], released: options.fetch(:released, false)) {|gem_path| install_gem(gem_path, install_dir, default) }
        elsif %r{\A(?:[a-zA-Z]:)?/.*\.gem\z}.match?(gem_name)
          install_gem(gem_name, install_dir, default)
        else
          gem_repo = options.fetch(:gem_repo, gem_repo1)
          install_gem("#{gem_repo}/gems/#{gem_name}.gem", install_dir, default)
        end
      end
    end

    def self.install_dev_bundler
      extend self

      with_built_bundler(nil, build_path: tmp_root) {|gem_path| install_gem(gem_path, pristine_system_gem_path) }
    end

    def install_gem(path, install_dir, default = false)
      raise ArgumentError, "`#{path}` does not exist!" unless File.exist?(path)

      require "rubygems/installer"

      with_simulated_platform do
        installer = Gem::Installer.at(
          path.to_s,
          install_dir: install_dir.to_s,
          document: [],
          ignore_dependencies: true,
          wrappers: true,
          env_shebang: true,
          force: true
        )
        installer.install
      end

      if default
        gem = Pathname.new(path).basename.to_s.match(/(.*)\.gem/)[1]

        # Revert Gem::Installer#write_spec and apply Gem::Installer#write_default_spec
        FileUtils.mkdir_p File.join(install_dir, "specifications", "default")
        File.rename File.join(install_dir, "specifications", gem + ".gemspec"),
          File.join(install_dir, "specifications", "default", gem + ".gemspec")

        # Revert Gem::Installer#write_cache_file
        File.delete File.join(install_dir, "cache", gem + ".gem")
      end
    end

    # Adds a trusted certificate
    def trust_cert(cert_file)
      sys_exec "#{gem_cmd} cert --add #{cert_file}"
    end

    def uninstall_gem(name, options = {})
      require "rubygems/uninstaller"

      gem_home = options.dig(:env, "GEM_HOME") || system_gem_path.to_s

      with_env_vars("GEM_HOME" => gem_home) do
        Gem.clear_paths

        uninstaller = Gem::Uninstaller.new(
          name,
          ignore: true,
          executables: true,
          all: true
        )
        uninstaller.uninstall
      ensure
        Gem.clear_paths
      end
    end

    def installed_gems_list(options = {})
      gem_home = options.dig(:env, "GEM_HOME") || system_gem_path.to_s

      # Temporarily set GEM_HOME for the command
      old_gem_home = ENV["GEM_HOME"]
      ENV["GEM_HOME"] = gem_home
      Gem.clear_paths

      begin
        require "rubygems/commands/list_command"

        # Capture output from the list command
        require "stringio"
        output_io = StringIO.new
        cmd = Gem::Commands::ListCommand.new
        cmd.ui = Gem::StreamUI.new(StringIO.new, output_io, StringIO.new, false)
        cmd.invoke
        output = output_io.string.strip
      ensure
        ENV["GEM_HOME"] = old_gem_home
        Gem.clear_paths
      end

      # Create a fake command execution so `out` helper works
      command_execution = Spec::CommandExecution.new("gem list", timeout: 60)
      command_execution.original_stdout << output
      command_execution.exitstatus = 0
      command_executions << command_execution

      output
    end

    def with_built_bundler(version = nil, opts = {}, &block)
      require_relative "builders"

      Builders::BundlerBuilder.new(self, "bundler", version)._build(opts, &block)
    end

    def with_gem_path_as(path)
      without_env_side_effects do
        ENV["GEM_HOME"] = path.to_s
        ENV["GEM_PATH"] = path.to_s
        ENV["BUNDLER_ORIG_GEM_HOME"] = nil
        ENV["BUNDLER_ORIG_GEM_PATH"] = nil
        yield
      end
    end

    # Windows has no `getconf`, and its current PATH holds the directories the
    # Ruby under test finds its DLLs in, so keep it as is there.
    def default_system_path
      Gem.win_platform? ? ENV["PATH"] : `getconf PATH`.strip
    end

    def with_path_as(path)
      without_env_side_effects do
        ENV["PATH"] = path.to_s
        ENV["BUNDLER_ORIG_PATH"] = nil
        yield
      end
    end

    def without_env_side_effects
      backup = ENV.to_hash
      yield
    ensure
      ENV.replace(backup)
    end

    # Simulate the platform set by BUNDLER_SPEC_PLATFORM for in-process
    # operations, mirroring what hax.rb does for subprocesses.
    def with_simulated_platform
      spec_platform = ENV["BUNDLER_SPEC_PLATFORM"]
      unless spec_platform
        return yield
      end

      old_arch = RbConfig::CONFIG["arch"]
      old_host_os = RbConfig::CONFIG["host_os"]

      if /mingw|mswin/.match?(spec_platform)
        Gem.class_variable_set(:@@win_platform, nil) # rubocop:disable Style/ClassVars
        RbConfig::CONFIG["host_os"] = spec_platform.gsub(/^[^-]+-/, "").tr("-", "_")
      end

      RbConfig::CONFIG["arch"] = spec_platform
      Gem::Platform.instance_variable_set(:@local, nil)
      Gem.instance_variable_set(:@platforms, [])

      yield
    ensure
      if spec_platform
        RbConfig::CONFIG["arch"] = old_arch
        RbConfig::CONFIG["host_os"] = old_host_os
        Gem::Platform.instance_variable_set(:@local, nil)
        Gem.instance_variable_set(:@platforms, [])
      end
    end

    def with_path_added(path)
      with_path_as([path.to_s, ENV["PATH"]].join(File::PATH_SEPARATOR)) do
        yield
      end
    end

    def break_git!
      FileUtils.mkdir_p(tmp("broken_path"))
      File.open(tmp("broken_path/git"), "w", 0o755) do |f|
        f.puts "#!/usr/bin/env ruby\nSTDERR.puts 'This is not the git you are looking for'\nexit 1"
      end

      ENV["PATH"] = "#{tmp("broken_path")}:#{ENV["PATH"]}"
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
      with_path_added(fake_git) { Bundler::Source::Git::GitProxy.full_version }
    end

    def with_fake_man
      FileUtils.mkdir_p(tmp("fake_man"))
      create_file(tmp("fake_man/man"), <<~SCRIPT)
        #!/usr/bin/env ruby
        puts ARGV.inspect
      SCRIPT
      with_path_added(tmp("fake_man")) { yield }
    end

    def pristine_system_gems(*gems)
      FileUtils.rm_r(system_gem_path)

      if gems.any?
        system_gems(*gems)
      else
        default_system_gems
      end
    end

    def cache_gems(*gems, gem_repo: gem_repo1)
      gems = gems.flatten

      FileUtils.mkdir_p("#{bundled_app}/vendor/cache")

      gems.each do |g|
        path = "#{gem_repo}/gems/#{g}.gem"
        raise ArgumentError, "`#{path}` does not exist!" unless File.exist?(path)
        FileUtils.cp(path, "#{bundled_app}/vendor/cache")
      end
    end

    def simulate_new_machine
      FileUtils.rm_r bundled_app(".bundle")
      pristine_system_gems
    end

    def default_system_gems
      FileUtils.cp_r pristine_system_gem_path, system_gem_path
    end

    def simulate_ruby_platform(ruby_platform)
      old = ENV["BUNDLER_SPEC_RUBY_PLATFORM"]
      ENV["BUNDLER_SPEC_RUBY_PLATFORM"] = ruby_platform.to_s
      yield
    ensure
      ENV["BUNDLER_SPEC_RUBY_PLATFORM"] = old
    end

    def simulate_platform(platform)
      old = ENV["BUNDLER_SPEC_PLATFORM"]
      ENV["BUNDLER_SPEC_PLATFORM"] = platform.to_s
      yield
    ensure
      ENV["BUNDLER_SPEC_PLATFORM"] = old if block_given?
    end

    def current_ruby_minor
      Gem.ruby_version.segments.tap {|s| s.delete_at(2) }.join(".")
    end

    def next_ruby_minor
      ruby_major_minor.map.with_index {|s, i| i == 1 ? s + 1 : s }.join(".")
    end

    def ruby_major_minor
      Gem.ruby_version.segments[0..1]
    end

    def revision_for(path)
      git("rev-parse HEAD", path).strip
    end

    def with_read_only(pattern)
      chmod = lambda do |dirmode, filemode|
        lambda do |f|
          mode = File.directory?(f) ? dirmode : filemode
          File.chmod(mode, f)
        end
      end

      Dir[pattern].each(&chmod[0o555, 0o444])
      yield
    ensure
      Dir[pattern].each(&chmod[0o755, 0o644])
    end

    # Simulate replacing TODOs with real values
    def prepare_gemspec(pathname)
      process_file(pathname) do |line|
        case line
        when /spec\.metadata\["(?:allowed_push_host|homepage_uri|source_code_uri|changelog_uri)"\]/, /spec\.homepage/
          line.gsub(/\=.*$/, '= "http://example.org"')
        when /spec\.summary/
          line.gsub(/\=.*$/, '= "A short summary of my new gem."')
        when /spec\.description/
          line.gsub(/\=.*$/, '= "A longer description of my new gem."')
        else
          line
        end
      end
    end

    def process_file(pathname)
      changed_lines = pathname.readlines.map do |line|
        yield line
      end
      File.open(pathname, "w") {|file| file.puts(changed_lines.join) }
    end

    def with_env_vars(env_hash, &block)
      current_values = {}
      env_hash.each do |k, v|
        current_values[k] = ENV[k]
        ENV[k] = v
      end
      block.call if block_given?
      env_hash.each do |k, _|
        ENV[k] = current_values[k]
      end
    end

    # Proxies are not unset for the whole suite because recording realworld
    # cassettes and building Rust extensions may need them. The original values
    # are restored after each example.
    def unset_proxy_env
      %w[http_proxy https_proxy no_proxy].each do |name|
        ENV.delete(name)
        ENV.delete(name.upcase)
      end
    end

    def exit_status_for_signal(signal_number)
      # For details see: https://en.wikipedia.org/wiki/Exit_status#Shell_and_scripts
      128 + signal_number
    end

    # Runs the block with a RecordingUI as Bundler.ui and returns that UI.
    def record_ui(**options)
      old_ui = Bundler.ui
      ui = Spec::RecordingUI.new(**options)
      Bundler.ui = ui
      yield
      ui
    ensure
      Bundler.ui = old_ui
    end

    # Stands in for the Bundler::Fetcher that remote specs load their gemspec
    # from. Without +remote_spec+, a fetch fails the example.
    def spec_fetcher_for(remote_spec)
      Struct.new(:uri, :remote_spec) do
        def fetch_spec(name_tuple)
          remote_spec || raise("Unexpected fetch of #{name_tuple.inspect}")
        end
      end.new(Gem::URI("https://rubygems.org/"), remote_spec)
    end

    def empty_repo4
      FileUtils.rm_r gem_repo4

      build_repo4 {}
    end

    private

    def match_source(contents)
      match = /source ["']?(?<source>http[^"']+)["']?/.match(contents)
      return unless match

      @gemfile_source = match[:source]
    end

    def git_root_dir?
      root.to_s == `git rev-parse --show-toplevel`.chomp
    end
  end
end
