# frozen_string_literal: true

require "stringio"
require "timeout"
require_relative "command_execution"
require_relative "path"

module Spec
  # Runs `bundle` inside the test process, which saves booting Ruby and Bundler
  # for every command. The helpers and their results stay the same. A command
  # that needs a process of its own still gets one, see .runnable?.
  #
  # Tag an example or a group with `:subprocess` to always run its commands in a
  # subprocess. That is needed where the running Bundler has to be the installed
  # copy, and where the command ends or replaces its process.
  module InProcess
    class ProcessEndingCall < StandardError; end

    # Kernel#exec and Kernel#exit! would end the test process without a report.
    module ProcessGuard
      def exec(...)
        InProcess.reject_process_ending_call!(:exec)
        super
      end

      def exit!(...)
        InProcess.reject_process_ending_call!(:exit!)
        super
      end

      # Ctrl-C has to reach RSpec, not only the running command.
      def trap(signal, ...)
        return "DEFAULT" if InProcess.running? && signal.to_s.delete_prefix("SIG") == "INT"
        super
      end
    end

    # These only replace Gem::Net::HTTP, so they can be loaded repeatedly.
    FAKE_SERVERS = %w[compact_index fail].map {|name| "#{Path.spec_dir}/support/artifice/#{name}.rb" }.freeze

    # The other BUNDLER_SPEC_* variables are read once, while a process boots.
    BUNDLER_SPEC_VARIABLES = %w[BUNDLER_SPEC_RUN BUNDLER_SPEC_GEM_REPO].freeze

    # Ruby takes its default encodings from these while it boots.
    LOCALE_VARIABLES = %w[LANG LC_ALL LC_CTYPE].freeze
    LOCALE = ENV.to_h.slice(*LOCALE_VARIABLES).freeze

    # These replace the process, load plugins, or take the defaults of their
    # options from the settings at the time Bundler::CLI is loaded.
    PROCESS_COMMANDS = %w[console e ex exe exec gem help open plugin].freeze

    # The process is replaced by man.
    HELP_OPTIONS = %w[-h --help].freeze

    def sys_exec(cmd, options = {}, &block)
      prefix = "#{Gem.ruby} #{installed_bindir.join("bundle")} "
      return super if block || @subprocess || stubs? || !cmd.start_with?(prefix)

      args = cmd.delete_prefix(prefix).shellsplit
      env = options[:env] || {}
      return super unless InProcess.runnable?(args, env, system_gem_path)

      execution = CommandExecution.new("#{cmd} (in process)", timeout: options[:timeout] || (Gem.win_platform? ? 120 : 60))
      InProcess.run(execution, args, env, options[:dir] || Dir.pwd, installed_bindir.join("bundle"))
      execution.raise_error! unless options[:raise_on_error] == false || execution.success?

      command_executions << execution
      execution.stdout
    end

    private

    # A command must not see what the example stubs.
    def stubs?
      space = RSpec::Mocks.space
      space.proxies.any? || space.any_instance_recorders.any?
    end

    class << self
      def runnable?(args, env, gem_home)
        return false if PROCESS_COMMANDS.include?(args.first) || args.intersect?(HELP_OPTIONS)

        requires = required_files(env)
        return false unless requires && (requires - FAKE_SERVERS) == [Path.hax.to_s] && requires.size == 2

        variables = ENV.to_h.merge(env).compact
        return false if variables.slice(*LOCALE_VARIABLES) != LOCALE

        variables = variables.keys
        return false if variables.include?("BUNDLER_VERSION") || variables.include?("BUNDLER_GEM_DEFAULT_DIR")
        return false if env.keys.any? {|name| name.start_with?("RUBY") && name != "RUBYOPT" }
        return false if variables.any? {|name| name.start_with?("BUNDLER_SPEC_") && !BUNDLER_SPEC_VARIABLES.include?(name) }

        # The command would run another Bundler than the one loaded here.
        Dir.children(gem_home.join("specifications")).grep(/\Abundler-\d/) == ["bundler-#{Bundler::VERSION}.gemspec"]
      end

      def run(execution, args, env, dir, program_name)
        out = StringIO.new
        err = StringIO.new
        started_at = Process.clock_gettime(Process::CLOCK_MONOTONIC)

        isolate(required_files(env)) do
          boot(args, env, dir, program_name, out, err)

          Timeout.timeout(execution.timeout) { load Path.exedir.join("bundle").to_s }
          execution.exitstatus = 0
        rescue SystemExit => e
          execution.exitstatus = e.status
        rescue Timeout::Error
        rescue StandardError, ScriptError, SystemStackError => e
          err.puts e.full_message(highlight: false)
          execution.exitstatus = 1
        end

        # Bundler can turn the timeout into an exit status of its own.
        if Process.clock_gettime(Process::CLOCK_MONOTONIC) - started_at >= execution.timeout
          execution.failure_reason = :timeout
          execution.exitstatus = 128 + Signal.list["INT"]
        end

        raise @process_ending_call if @process_ending_call
      ensure
        execution.original_stdout << out.string
        execution.original_stderr << err.string
      end

      def running?
        @pid == Process.pid
      end

      def reject_process_ending_call!(name)
        return unless running?

        # Bundler can rescue the error, so it is raised again by .run.
        @process_ending_call = ProcessEndingCall.new(
          "`#{name}` was called by a `bundle` command that runs inside the test process. " \
          "Tag the example with `:subprocess`."
        )
        raise @process_ending_call
      end

      private

      def required_files(env)
        flags = env["RUBYOPT"].to_s.split(" ")
        flags.map {|flag| flag.delete_prefix("-r") } if flags.all? {|flag| flag.start_with?("-r") }
      end

      # Puts the process in the state a new one has when it loads exe/bundle.
      def boot(args, env, dir, program_name, out, err)
        $stdin = StringIO.new
        $stdout = out
        $stderr = err
        $PROGRAM_NAME = program_name.to_s
        ARGV.replace(args)

        ENV.update(env.except("RUBYOPT"))
        Dir.chdir(dir)

        [:@config_file, :@config_home, :@configuration, :@platforms, :@sources, :@state_file, :@state_home].each {|name| Gem.instance_variable_set(name, nil) }
        Gem::RemoteFetcher.instance_variable_set(:@fetcher, nil)
        Gem.clear_paths

        # The binstub activates the installed copy, which also has a cached .gem.
        Gem.loaded_specs.delete("bundler")
        Gem.loaded_specs["bundler"] = Gem::Specification.find_by_full_name("bundler-#{Bundler::VERSION}")

        preserver = Bundler::EnvironmentPreserver.from_env
        Bundler::ORIGINAL_ENV.replace(preserver.restore)
        preserver.replace_with_backup

        # Bundler::Fetcher reads these settings once, while it is loaded.
        Bundler::Fetcher.redirect_limit = Bundler.settings[:redirect]
        Bundler::Fetcher.api_timeout = Bundler.settings[:timeout]
        Bundler::Fetcher.max_retries = Bundler.settings[:retry]
        Bundler::Source::Git::GitProxy.reset
      end

      def isolate(requires)
        # Threads that the command starts join this group. Threads of the runtime
        # do not, such as the finalizer thread of Java, which never ends.
        original_group = Thread.current.group
        command_group = ThreadGroup.new.add(Thread.current)
        restores = [keep_globals]
        $VERBOSE = false
        load_shared_libraries
        restores << use_fake_server(requires.find {|file| FAKE_SERVERS.include?(file) })
        restores << keep_loaded_code
        [Gem, Bundler].each {|mod| restores << keep_methods(mod) }
        [Gem, Gem::RemoteFetcher, Bundler::Fetcher, Bundler::FriendlyErrors].each {|mod| restores << keep_variables(mod) }
        [Gem::Deprecate, Bundler, Bundler::Plugin].each {|mod| restores << keep_variables(mod, clear: true) }
        Bundler::Plugin.reset!

        @process_ending_call = nil
        @pid = Process.pid
        yield
      ensure
        # Bundler leaves the workers of a failed command running.
        original_group.add(Thread.current)
        command_group.list.each(&:kill).each(&:join)
        @pid = nil
        Bundler.reset_rubygems!
        restores.reverse_each(&:call)
        Gem.clear_paths
        Bundler::Source::Git::GitProxy.reset
      end

      # These outlive the command, so what they read while they are loaded must
      # come neither from its fake server nor from the settings of its example.
      def load_shared_libraries
        return if @loaded

        restore = keep_globals
        ENV.delete_if {|name, _| name.start_with?("BUNDLE_") }
        ENV["BUNDLE_IGNORE_CONFIG"] = "true"
        Bundler.reset_settings_and_root!

        require "rubygems/request"
        require "rubygems/remote_fetcher"
        require "bundler/cli"
        require "bundler/fetcher"
        require "bundler/friendly_errors"
        require "bundler/plugin"
        require_relative "hax"

        [Kernel, Kernel.singleton_class, Process.singleton_class, Signal.singleton_class].each {|mod| mod.prepend(ProcessGuard) }
        @loaded = true
      ensure
        if restore
          Bundler.reset_settings_and_root!
          restore.call
        end
      end

      def keep_globals
        env = ENV.to_h
        original_env = Bundler::ORIGINAL_ENV.dup
        argv = ARGV.dup
        dir = Dir.pwd
        stdin = $stdin
        stdout = $stdout
        stderr = $stderr
        verbose = $VERBOSE
        program_name = $PROGRAM_NAME
        ui = Gem::DefaultUserInteraction.ui

        lambda do
          Gem::DefaultUserInteraction.ui = ui
          $PROGRAM_NAME = program_name
          $stdin = stdin
          $stdout = stdout
          $stderr = stderr
          Dir.chdir(dir)
          ARGV.replace(argv)
          Bundler::ORIGINAL_ENV.replace(original_env)
          ENV.replace(env)
          $VERBOSE = verbose
        end
      end

      # Called before keep_loaded_code, because the server stays loaded.
      def use_fake_server(file)
        http = Gem::Net::HTTP
        client = Gem::Request::ConnectionPools.client
        load file
        # A Gemfile can redefine methods of the server, which stays loaded.
        Artifice.replace_net_http(Gem::Net::HTTP.dup)
        Gem::Request::ConnectionPools.client = Gem::Net::HTTP

        lambda do
          Artifice.replace_net_http(http)
          Gem::Request::ConnectionPools.client = client
        end
      end

      # A gemspec or a plugin in tmp/ can have other contents under the same
      # path in the next example, so what was loaded from there is forgotten.
      def keep_loaded_code
        load_path = $LOAD_PATH.dup
        features = $LOADED_FEATURES.size
        constants = Object.constants
        tmp = "#{Path.tmp}/"

        lambda do
          $LOAD_PATH.replace(load_path)

          if $LOADED_FEATURES.drop(features).any? {|path| path.start_with?(tmp) }
            $LOADED_FEATURES.reject! {|path| path.start_with?(tmp) }
          end

          (Object.constants - constants).each do |name|
            file, = Object.const_source_location(name)
            Object.send(:remove_const, name) if file&.start_with?(tmp)
          end
        end
      end

      # A Gemfile or a gemspec can redefine methods such as Gem.bindir or Bundler.ui.
      def keep_methods(mod)
        # JRuby also lists methods that were undefined.
        list = -> { mod.singleton_methods(false).select {|name| mod.respond_to?(name) } }
        methods = list.call.to_h {|name| [name, mod.method(name)] }

        lambda do
          list.call.each do |name|
            next if methods[name] == mod.method(name)

            mod.singleton_class.send(:remove_method, name)
            mod.define_singleton_method(name, methods[name]) if methods[name]
          end
        end
      end

      def keep_variables(mod, clear: false)
        values = mod.instance_variables.to_h do |name|
          value = mod.instance_variable_get(name)
          [name, [value, (value.dup if value.instance_of?(Array) || value.instance_of?(Hash))]]
        end
        mod.instance_variables.each {|name| mod.remove_instance_variable(name) } if clear

        lambda do
          (mod.instance_variables - values.keys).each {|name| mod.remove_instance_variable(name) }
          values.each do |name, (value, contents)|
            value.replace(contents) if contents && !value.frozen?
            mod.instance_variable_set(name, value)
          end
        end
      end
    end
  end
end
