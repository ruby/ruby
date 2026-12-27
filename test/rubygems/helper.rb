# frozen_string_literal: true

require "rubygems"

begin
  raise LoadError if ENV["GEM_COMMAND"]

  require "simplecov"

  unless ENV["SIMPLECOV_SUBPROCESS"]
    SimpleCov.start do
      command_name "rubygems"
      root File.expand_path("../..", __dir__)
      coverage_dir File.expand_path("../../coverage", __dir__)

      skip "/test/"
      skip "/bundler/"
      skip "/tool/"
      skip "/lib/rubygems/vendor/"
      skip ".gemspec"
    end

    SimpleCov.print_error_status = false

    # Prevent SimpleCov from running in subprocesses spawned by assert_separately
    ENV["SIMPLECOV_SUBPROCESS"] = "1"
  end
rescue LoadError
  # SimpleCov is not installed
end

begin
  gem "test-unit", "~> 3.0"
rescue Gem::LoadError
end

require "test/unit"

# Without this, a filter that matches no test exits successfully. ruby/ruby runs
# these tests with its own runner, which has no collectors.
if Test::Unit::AutoRunner.respond_to?(:register_collector)
  collector = Test::Unit::AutoRunner.collector(:descendant)
  Test::Unit::AutoRunner.register_collector(:descendant) do |runner|
    suite = collector[runner]
    if suite.empty? && runner.filters.any?
      warn "No tests matched the given filters, so nothing was run."
      suite = nil
    end
    suite
  end
end

require "digest"
require "fileutils"
require "pathname"
require "pp"
require "rubygems/installer"
require "rubygems/package"
require "shellwords"
require "tmpdir"
require "rubygems/vendor/uri/lib/uri"
require "zlib"
require_relative "mock_gem_ui"
require_relative "pem_utilities"
require_relative "fake_credential_backend"
require_relative "pqc_utilities"

# JRuby on Windows raises TypeError inside File.symlink (the wincode helper
# trips on a nil path), so any test that exercises Gem::Installer's symlink
# branch fails to even install the gem. Real users hit the wrapper branch via
# `gem install` (DependencyInstaller passes wrappers: true), so mirror that
# default for direct Gem::Installer.at callers in the test suite.
if Gem.win_platform? && Gem.java_platform?
  module Gem::InstallerDefaultWrappersOnJRubyWindows
    def at(path, options = {})
      super(path, { wrappers: true }.merge(options))
    end

    def for_spec(spec, options = {})
      super(spec, { wrappers: true }.merge(options))
    end
  end
  Gem::Installer.singleton_class.prepend(Gem::InstallerDefaultWrappersOnJRubyWindows)
end

module Gem
  ##
  # Allows setting the gem path searcher.

  def self.searcher=(searcher)
    @searcher = searcher
  end

  ##
  # Allows toggling Windows behavior.

  def self.win_platform=(val)
    @@win_platform = val
  end

  ##
  # Allows setting path to Ruby.

  def self.ruby=(ruby)
    @ruby = ruby
  end

  ##
  # Sets the default user interaction to a MockGemUi.

  module DefaultUserInteraction
    @ui = Gem::MockGemUi.new
  end
end

require "rubygems/command"

class Gem::Command
  ##
  # Allows resetting the hash of specific args per command.

  def self.specific_extra_args_hash=(value)
    @specific_extra_args_hash = value
  end
end

class Gem::Installer
  # Copy from Gem::Installer#install with install_as_default option from old version
  def install_default_gem
    pre_install_checks

    run_pre_install_hooks

    spec.loaded_from = default_spec_file

    FileUtils.rm_rf gem_dir
    FileUtils.rm_rf spec.extension_dir

    dir_mode = options[:dir_mode]
    FileUtils.mkdir_p gem_dir, mode: dir_mode && 0o755

    extract_bin
    write_default_spec

    generate_bin
    generate_plugins

    File.chmod(dir_mode, gem_dir) if dir_mode

    say spec.post_install_message if options[:post_install_message] && !spec.post_install_message.nil?

    Gem::Specification.add_spec(spec)

    load_plugin

    run_post_install_hooks

    spec
  rescue Errno::EACCES => e
    # Permission denied - /path/to/foo
    raise Gem::FilePermissionError, e.message.split(" - ").last
  end
end

##
# RubyGemTestCase provides a variety of methods for testing rubygems and
# gem-related behavior in a sandbox.  Through RubyGemTestCase you can install
# and uninstall gems, fetch remote gems through a stub fetcher and be assured
# your normal set of gems is not affected.

class Gem::TestCase < Test::Unit::TestCase
  attr_accessor :fetcher # :nodoc:

  attr_accessor :gem_repo # :nodoc:

  attr_accessor :uri # :nodoc:

  def assert_activate(expected, *specs)
    specs.each do |spec|
      case spec
      when String then
        Gem::Specification.find_by_name(spec).activate
      when Gem::Specification then
        spec.activate
      else
        flunk spec.inspect
      end
    end

    loaded = Gem.loaded_specs.values.map(&:full_name)

    assert_equal expected.sort, loaded.sort if expected
  end

  def assert_directory_exists(path, msg = nil)
    msg = build_message(msg, "Expected path '#{path}' to be a directory")
    assert_path_exist path
    assert File.directory?(path), msg
  end

  def refute_directory_exists(path, msg = nil)
    msg = build_message(msg, "Expected path '#{path}' not to be a directory")
    assert_path_not_exist path
    refute File.directory?(path), msg
  end

  # Originally copied from minitest/assertions.rb
  def capture_subprocess_io
    require "tempfile"

    captured_stdout = Tempfile.new("out")
    captured_stderr = Tempfile.new("err")

    orig_stdout = $stdout.dup
    orig_stderr = $stderr.dup
    $stdout.reopen captured_stdout
    $stderr.reopen captured_stderr

    yield

    $stdout.rewind
    $stderr.rewind

    [captured_stdout.read, captured_stderr.read]
  ensure
    $stdout.reopen orig_stdout
    $stderr.reopen orig_stderr

    orig_stdout.close
    orig_stderr.close
    captured_stdout.close!
    captured_stderr.close!
  end

  ##
  # Sets the ENABLE_SHARED entry in RbConfig::CONFIG to +value+ and restores
  # the original value when the block ends

  def enable_shared(value)
    enable_shared = RbConfig::CONFIG["ENABLE_SHARED"]
    RbConfig::CONFIG["ENABLE_SHARED"] = value

    yield
  ensure
    if enable_shared
      RbConfig::CONFIG["ENABLE_SHARED"] = enable_shared
    else
      RbConfig::CONFIG.delete "ENABLE_SHARED"
    end
  end

  ##
  # Overrides the Gem.install_extension_in_lib function and restores the
  # original when the block ends
  #
  def extension_in_lib(value = true) # :nodoc:
    Gem.stub(:install_extension_in_lib, value) { yield }
  end

  ##
  # Sets the vendordir entry in RbConfig::CONFIG to +value+ and restores the
  # original value when the block ends
  #
  def vendordir(value)
    vendordir = RbConfig::CONFIG["vendordir"]

    if value
      RbConfig::CONFIG["vendordir"] = value
    else
      RbConfig::CONFIG.delete "vendordir"
    end

    yield
  ensure
    if vendordir
      RbConfig::CONFIG["vendordir"] = vendordir
    else
      RbConfig::CONFIG.delete "vendordir"
    end
  end

  ##
  # Sets the bindir entry in RbConfig::CONFIG to +value+ and restores the
  # original value when the block ends
  #
  def bindir(value)
    with_clean_path_to_ruby do
      bindir = RbConfig::CONFIG["bindir"]

      if value
        RbConfig::CONFIG["bindir"] = value
      else
        RbConfig::CONFIG.delete "bindir"
      end

      begin
        yield
      ensure
        if bindir
          RbConfig::CONFIG["bindir"] = bindir
        else
          RbConfig::CONFIG.delete "bindir"
        end
      end
    end
  end

  ##
  # Sets the EXEEXT entry in RbConfig::CONFIG to +value+ and restores the
  # original value when the block ends
  #
  def exeext(value)
    exeext = RbConfig::CONFIG["EXEEXT"]

    if value
      RbConfig::CONFIG["EXEEXT"] = value
    else
      RbConfig::CONFIG.delete "EXEEXT"
    end

    yield
  ensure
    if exeext
      RbConfig::CONFIG["EXEEXT"] = exeext
    else
      RbConfig::CONFIG.delete "EXEEXT"
    end
  end

  def scan_make_command_lines(output)
    output.scan(/^#{Regexp.escape make_command}(?:[[:blank:]].*)?$/)
  end

  def parse_make_command_line_targets(line)
    args = line.sub(/^#{Regexp.escape make_command}/, "").shellsplit

    targets = []

    args.each do |arg|
      case arg
      when /\A(\w+)=/
      else
        targets << arg
      end
    end

    targets << "" if targets.empty?

    targets
  end

  def assert_contains_make_command(target, output, msg = nil)
    if output.include?("\n")
      msg = build_message(msg,
        format("Expected output containing make command \"%s\", but was \n\nBEGIN_OF_OUTPUT\n%sEND_OF_OUTPUT", format("%s %s", make_command, target).rstrip, output))
    else
      msg = build_message(msg,
        format('Expected make command "%s", but was "%s"', format("%s %s", make_command, target).rstrip, output))
    end

    assert scan_make_command_lines(output).any? {|line|
      targets = parse_make_command_line_targets(line)

      if targets.include?(target)
        true
      else
        false
      end
    }, msg
  end

  include Gem::DefaultUserInteraction

  ##
  # #setup prepares a sandboxed location to install gems.  All installs are
  # directed to a temporary directory.  All install plugins are removed.
  #
  # If the +RUBY+ environment variable is set the given path is used for
  # Gem::ruby.  The local platform is set to <tt>i386-mswin32</tt> for Windows
  # or <tt>i686-darwin8.10.1</tt> otherwise.

  def setup
    @orig_hooks = {}
    @orig_env = ENV.to_hash

    top_srcdir = __dir__ + "/../.."
    @tmp = File.expand_path(ENV.fetch("GEM_TEST_TMPDIR", "tmp"), top_srcdir)

    FileUtils.mkdir_p(@tmp, mode: 0o700) # =rwx
    @tmp = File.realpath(@tmp)

    @tempdir = Dir.mktmpdir("test_rubygems_", @tmp)

    # @tmp lives inside the checkout by default, so stop git repository
    # discovery from walking up into the checkout itself. Otherwise a git
    # command run in a non-repository directory under @tempdir could mutate
    # the checkout's own (possibly worktree-shared) .git/config.
    ENV["GIT_CEILING_DIRECTORIES"] = File.realpath(top_srcdir)

    ENV["GEM_VENDOR"] = nil
    ENV["GEMRC"] = nil
    # Left set, this points the suite at the real OS credential store, where
    # tests that clear an API key would delete the developer's own.
    ENV["RUBYGEMS_CREDENTIAL_STORE"] = nil
    ENV["XDG_CACHE_HOME"] = nil
    ENV["XDG_CONFIG_HOME"] = nil
    ENV["XDG_DATA_HOME"] = nil
    ENV["XDG_STATE_HOME"] = nil
    ENV["MAKEFLAGS"] = nil
    ENV["SOURCE_DATE_EPOCH"] = nil
    ENV["GITHUB_ACTIONS"] = nil
    ENV["BUNDLER_VERSION"] = nil
    ENV["BUNDLE_CONFIG"] = nil
    ENV["BUNDLE_USER_CONFIG"] = nil
    ENV["BUNDLE_USER_HOME"] = nil
    # Cooldown resolution reads Bundler's settings, so a developer running the
    # suite with one configured would otherwise see it applied to the fixtures.
    ENV["BUNDLE_COOLDOWN"] = nil
    ENV["RUBYGEMS_PREVENT_UPDATE_SUGGESTION"] = "true"

    # Child ruby processes inherit RUBY_BOX and print an experimental
    # warning on startup, breaking assertions on subprocess stderr.
    ENV["RUBYOPT"] = [ENV["RUBYOPT"], "-W:no-experimental"].compact.join(" ") if ruby_box_enabled?

    @current_dir = Dir.pwd
    @fetcher     = nil

    @back_ui                       = Gem::DefaultUserInteraction.ui
    @ui                            = Gem::MockGemUi.new
    # This needs to be a new instance since we call use_ui(@ui) when we want to
    # capture output
    Gem::DefaultUserInteraction.ui = Gem::MockGemUi.new

    @orig_system_wide_config_file = Gem::ConfigFile::SYSTEM_WIDE_CONFIG_FILE
    Gem::ConfigFile.send :remove_const, :SYSTEM_WIDE_CONFIG_FILE
    Gem::ConfigFile.send :const_set, :SYSTEM_WIDE_CONFIG_FILE,
                         File.join(@tempdir, "system-gemrc")

    @gemhome  = File.join @tempdir, "gemhome"
    @userhome = File.join @tempdir, "userhome"
    @statehome = File.join @tempdir, "statehome"
    ENV["GEM_SPEC_CACHE"] = File.join @tempdir, "spec_cache"

    @orig_ruby = if ENV["RUBY"]
      ruby = Gem.ruby
      Gem.ruby = ENV["RUBY"]
      ruby
    end

    @git = ENV["GIT"] || "git#{RbConfig::CONFIG["EXEEXT"]}"

    Gem.ensure_gem_subdirectories @gemhome
    Gem.ensure_default_gem_subdirectories @gemhome

    @orig_load_path = $LOAD_PATH.dup
    $LOAD_PATH.map! do |s|
      expand_path = begin
                      File.realpath(s)
                    rescue StandardError
                      File.expand_path(s)
                    end
      if expand_path != s
        if s.instance_variable_defined?(:@gem_prelude_index)
          expand_path.instance_variable_set(:@gem_prelude_index, expand_path)
        end
        expand_path.freeze if s.frozen?
        s = expand_path
      end
      s
    end

    Dir.chdir @tempdir

    ENV["HOME"] = @userhome
    # Remove "RUBY_CODESIGN", which is used by mkmf-generated Makefile to
    # sign extension bundles on macOS, to avoid trying to find the specified key
    # from the fake $HOME/Library/Keychains directory.
    ENV.delete "RUBY_CODESIGN"
    Gem.instance_variable_set :@config_file, nil
    Gem.instance_variable_set :@user_home, nil
    Gem.instance_variable_set :@config_home, nil
    Gem.instance_variable_set :@data_home, nil
    Gem.instance_variable_set :@state_home, @statehome
    Gem.instance_variable_set :@state_file, nil
    Gem.instance_variable_set :@gemdeps, nil
    Gem.instance_variable_set :@env_requirements_by_name, nil
    Gem.send :remove_instance_variable, :@ruby_version if
      Gem.instance_variables.include? :@ruby_version

    FileUtils.mkdir_p @userhome

    ENV["GEM_PRIVATE_KEY_PASSPHRASE"] = PRIVATE_KEY_PASSPHRASE

    Gem.instance_variable_set(:@default_specifications_dir, File.join(@gemhome, "specifications", "default"))
    if Gem.java_platform?
      @orig_default_gem_home = RbConfig::CONFIG["default_gem_home"]
      RbConfig::CONFIG["default_gem_home"] = @gemhome
    else
      Gem.instance_variable_set(:@default_dir, @gemhome)
    end

    @orig_bindir = RbConfig::CONFIG["bindir"]
    RbConfig::CONFIG["bindir"] = File.join @gemhome, "bin"

    @orig_sitelibdir = RbConfig::CONFIG["sitelibdir"]
    new_sitelibdir = @orig_sitelibdir.sub(RbConfig::CONFIG["prefix"], @gemhome)
    $LOAD_PATH.insert(Gem.load_path_insert_index, new_sitelibdir)
    RbConfig::CONFIG["sitelibdir"] = new_sitelibdir

    @orig_mandir = RbConfig::CONFIG["mandir"]
    RbConfig::CONFIG["mandir"] = File.join @gemhome, "share", "man"

    Gem::Specification.unresolved_deps.clear
    Gem.use_paths(@gemhome)

    Gem.loaded_specs.clear
    Gem.instance_variable_set(:@activated_gem_paths, 0)
    Gem.clear_default_specs

    Gem.configuration.verbose = true
    Gem.configuration.update_sources = true

    Gem::RemoteFetcher.fetcher = Gem::FakeFetcher.new

    @gem_repo = "http://gems.example.com/"
    Gem.instance_variable_set :@default_sources, [@gem_repo]
    Gem.instance_variable_set :@sources, nil
    @uri = Gem::URI.parse @gem_repo

    Gem.searcher = nil
    Gem::SpecFetcher.fetcher = nil

    @orig_arch = RbConfig::CONFIG["arch"]

    if Gem.win_platform?
      util_set_arch "i386-mswin32"
    else
      util_set_arch "i686-darwin8.10.1"
    end

    %w[post_install_hooks done_installing_hooks post_uninstall_hooks pre_uninstall_hooks pre_install_hooks pre_reset_hooks post_reset_hooks post_build_hooks].each do |name|
      @orig_hooks[name] = Gem.send(name).dup
    end

    Gem::Platform.const_get(:GENERIC_CACHE).clear
    Gem::Platform.const_get(:GENERICS).each {|g| Gem::Platform.const_get(:GENERIC_CACHE)[g] = g }

    @marshal_version = "#{Marshal::MAJOR_VERSION}.#{Marshal::MINOR_VERSION}"
    @orig_loaded_features = $LOADED_FEATURES.dup
  end

  ##
  # #teardown restores the process to its original state and removes the
  # tempdir

  def teardown
    $LOAD_PATH.replace @orig_load_path if @orig_load_path
    if @orig_loaded_features
      if @orig_load_path
        ($LOADED_FEATURES - @orig_loaded_features).each do |feat|
          $LOADED_FEATURES.delete(feat) if feat.start_with?(@tmp)
        end
      else
        $LOADED_FEATURES.replace @orig_loaded_features
      end
    end

    RbConfig::CONFIG["arch"] = @orig_arch

    if defined? Gem::RemoteFetcher
      Gem::RemoteFetcher.fetcher = nil
    end

    if defined? Gem::Cooldown
      Gem::Cooldown.reset_warned_missing_created_at
      Gem::Cooldown.reset_warned_invalid_days
    end

    Dir.chdir @current_dir

    ENV.replace(@orig_env)

    Gem::ConfigFile.send :remove_const, :SYSTEM_WIDE_CONFIG_FILE
    Gem::ConfigFile.send :const_set, :SYSTEM_WIDE_CONFIG_FILE,
                         @orig_system_wide_config_file

    Gem.ruby = @orig_ruby if @orig_ruby

    RbConfig::CONFIG["mandir"] = @orig_mandir
    RbConfig::CONFIG["sitelibdir"] = @orig_sitelibdir
    RbConfig::CONFIG["bindir"] = @orig_bindir

    Gem.instance_variable_set :@default_specifications_dir, nil
    if Gem.java_platform?
      RbConfig::CONFIG["default_gem_home"] = @orig_default_gem_home
    else
      Gem.instance_variable_set :@default_dir, nil
    end

    Gem::Specification.unresolved_deps.clear
    Gem.refresh

    @orig_hooks.each do |name, hooks|
      Gem.send(name).replace hooks
    end

    @back_ui.close

    FileUtils.rm_rf @tempdir

    refute_directory_exists @tempdir, "#{@tempdir} used by test #{method_name} is still in use"
  end

  def credential_setup
    @temp_cred = File.join(@userhome, ".gem", "credentials")
    FileUtils.mkdir_p File.dirname(@temp_cred)
    File.write @temp_cred, ":rubygems_api_key: 701229f217cdf23b1344c7b4b54ca97"
    File.chmod 0o600, @temp_cred
  end

  def credential_teardown
    FileUtils.rm_rf @temp_cred
  end

  ##
  # Runs the block with Gem::CredentialStore.instance backed by an
  # in-memory Gem::FakeCredentialBackend, so credential_store-enabled code paths
  # can be exercised without touching a real OS credential store.

  def with_fake_credential_store
    require "rubygems/credential_store"
    Gem::CredentialStore.instance = Gem::CredentialStore.new(backend: Gem::FakeCredentialBackend.new)
    yield Gem::CredentialStore.instance
  ensure
    Gem::CredentialStore.reset!
  end

  def common_installer_setup
    common_installer_teardown

    Gem.post_build do |installer|
      @post_build_hook_arg = installer
      true
    end

    Gem.post_install do |installer|
      @post_install_hook_arg = installer
    end

    Gem.post_uninstall do |uninstaller|
      @post_uninstall_hook_arg = uninstaller
    end

    Gem.pre_install do |installer|
      @pre_install_hook_arg = installer
      true
    end

    Gem.pre_uninstall do |uninstaller|
      @pre_uninstall_hook_arg = uninstaller
    end
  end

  def common_installer_teardown
    Gem.post_build_hooks.clear
    Gem.post_install_hooks.clear
    Gem.done_installing_hooks.clear
    Gem.post_reset_hooks.clear
    Gem.post_uninstall_hooks.clear
    Gem.pre_install_hooks.clear
    Gem.pre_reset_hooks.clear
    Gem.pre_uninstall_hooks.clear
  end

  def without_any_upwards_gemfiles
    ENV["BUNDLE_GEMFILE"] = File.join(@tempdir, "Gemfile")
  end

  def with_env(overrides, &block)
    orig_env = ENV.to_h
    ENV.replace(overrides)
    begin
      block.call
    ensure
      ENV.replace(orig_env)
    end
  end

  ##
  # A git_gem is used with a gem dependencies file.  The gem created here
  # has no files, just a gem specification for the given +name+ and +version+.
  #
  # Yields the +specification+ to the block, if given

  def git_gem(name = "a", version = 1)
    have_git?

    directory = File.join "git", name
    directory = File.expand_path directory

    git_spec = Gem::Specification.new name, version do |specification|
      yield specification if block_given?
    end

    FileUtils.mkdir_p directory

    gemspec = "#{name}.gemspec"

    File.open File.join(directory, gemspec), "w" do |io|
      io.write git_spec.to_ruby
    end

    head = nil

    Dir.chdir directory do
      unless File.exist? ".git"
        system @git, "init", "--quiet", exception: true
        system @git, "config", "user.name",  "RubyGems Tests", exception: true
        system @git, "config", "user.email", "rubygems@example", exception: true
      end

      system @git, "add", gemspec
      system @git, "commit", "-a", "-m", "a non-empty commit message", "--quiet"
      head = Gem::Util.popen(@git, "rev-parse", "HEAD").strip
    end

    [name, git_spec.version, directory, head]
  end

  ##
  # Skips this test unless you have a git executable

  def have_git?
    return if in_path? @git

    pend "cannot find git executable, use GIT environment variable to set"
  end

  def in_path?(executable) # :nodoc:
    return true if %r{\A([A-Z]:|/)}.match?(executable) && File.exist?(executable)

    ENV["PATH"].split(File::PATH_SEPARATOR).any? do |directory|
      File.exist? File.join directory, executable
    end
  end

  ##
  # Builds and installs the Gem::Specification +spec+

  def install_gem(spec, options = {})
    require "rubygems/installer"

    gem = spec.cache_file

    unless File.exist? gem
      use_ui Gem::MockGemUi.new do
        Dir.chdir @tempdir do
          Gem::Package.build spec
        end
      end

      gem = File.join(@tempdir, File.basename(gem))
    end

    Gem::Installer.at(gem, options.merge({ wrappers: true })).install
  end

  ##
  # Builds and installs the Gem::Specification +spec+ into the user dir

  def install_gem_user(spec)
    install_gem spec, user_install: true
  end

  ##
  # Uninstalls the Gem::Specification +spec+
  def uninstall_gem(spec)
    require "rubygems/uninstaller"

    Class.new(Gem::Uninstaller) do
      def ask_if_ok(spec)
        true
      end
    end.new(spec.name, executables: true, user_install: true).uninstall
  end

  ##
  # Enables pretty-print for all tests

  def mu_pp(obj)
    s = String.new
    s = PP.pp obj, s
    s = s.force_encoding(Encoding.default_external)
    s.chomp
  end

  ##
  # Reads a Marshal file at +path+

  def read_cache(path)
    File.open path.dup, "rb" do |io|
      Marshal.load io.read
    end
  end

  ##
  # Reads a binary file at +path+

  def read_binary(path)
    Gem.read_binary path
  end

  ##
  # Writes a binary file to +path+ which is relative to +@gemhome+

  def write_file(path)
    path = File.join @gemhome, path unless Pathname.new(path).absolute?
    dir = File.dirname path
    FileUtils.mkdir_p dir unless File.directory? dir

    File.open path, "wb" do |io|
      yield io if block_given?
    end

    path
  end

  def write_dummy_extconf(gem_name)
    write_file File.join(@tempdir, "extconf.rb") do |io|
      io.puts "require 'mkmf'"
      yield io if block_given?
      io.puts "create_makefile '#{gem_name}'"
    end
  end

  ##
  # Load a YAML string using the safe loader with gem-spec permitted classes.

  def load_yaml(yaml)
    Gem::SafeYAML.safe_load(yaml)
  end

  ##
  # Load a YAML file, the psych 3 way

  def load_yaml_file(file)
    require "rubygems/config_file"
    Gem::ConfigFile.load_with_rubygems_config_hash(File.read(file))
  end

  def all_spec_names
    Gem::Specification.map(&:full_name)
  end

  ##
  # Creates a Gem::Specification with a minimum of extra work.  +name+ and
  # +version+ are the gem's name and version,  platform, author, email,
  # homepage, summary and description are defaulted.  The specification is
  # yielded for customization.
  #
  # The gem is added to the installed gems in +@gemhome+ and the runtime.
  #
  # Use this with #write_file to build an installed gem.

  def quick_gem(name, version = "2")
    require "rubygems/specification"

    spec = Gem::Specification.new do |s|
      s.platform    = Gem::Platform::RUBY
      s.name        = name
      s.version     = version
      s.author      = "A User"
      s.email       = "example@example.com"
      s.homepage    = "http://example.com"
      s.summary     = "this is a summary"
      s.description = "This is a test description"

      yield(s) if block_given?
    end

    written_path = write_file spec.spec_file do |io|
      io.write spec.to_ruby_for_cache
    end

    spec.loaded_from = written_path

    Gem::Specification.reset

    spec
  end

  ##
  # Builds a gem from +spec+ and places it in <tt>File.join @gemhome,
  # 'cache'</tt>.  Automatically creates files based on +spec.files+

  def util_build_gem(spec, ruby_abi: nil)
    dir = spec.gem_dir
    FileUtils.mkdir_p dir

    Dir.chdir dir do
      spec.files.each do |file|
        next if File.exist? file
        FileUtils.mkdir_p File.dirname(file)

        File.open file, "w" do |fp|
          fp.puts "# #{file}"
        end
      end

      built_gem_name = nil
      content_addressable = false
      if ruby_abi
        spec.required_ruby_version = Gem::ContentAddress.ruby_abi_requirement(ruby_abi)
        content_addressable = true
      end
      use_ui Gem::MockGemUi.new do
        built_gem_name = Gem::Package.build spec, content_addressable: content_addressable
      end

      cache = File.join File.dirname(spec.cache_file), File.basename(built_gem_name)
      FileUtils.mv File.basename(cache), cache
      cache
    end
  end

  def util_remove_gem(spec)
    FileUtils.rm_rf spec.cache_file
    FileUtils.rm_rf spec.spec_file
  end

  ##
  # Removes all installed gems from +@gemhome+.

  def util_clear_gems
    FileUtils.rm_rf File.join(@gemhome, "gems")
    FileUtils.mkdir File.join(@gemhome, "gems")
    FileUtils.rm_rf File.join(@gemhome, "specifications")
    FileUtils.mkdir File.join(@gemhome, "specifications")
    Gem::Specification.reset
  end

  ##
  # Install the provided specs

  def install_specs(*specs)
    specs.each do |spec|
      Gem::Installer.for_spec(spec, force: true).install
    end

    Gem.searcher = nil
  end

  ##
  # Installs the provided default specs including writing the spec file

  def install_default_gems(*specs)
    specs.each do |spec|
      installer = Gem::Installer.for_spec(spec)
      installer.install_default_gem
      Gem.register_default_spec(spec)
    end
  end

  def loaded_spec_names
    Gem.loaded_specs.values.map(&:full_name).sort
  end

  def unresolved_names
    Gem::Specification.unresolved_deps.values.map(&:to_s).sort
  end

  def new_default_spec(name, version, deps = nil, *files, executable: false)
    spec = util_spec name, version, deps

    if executable
      spec.executables = %w[executable]

      write_file File.join(@tempdir, "bin", "executable")
    end

    spec.loaded_from = File.join(@gemhome, "specifications", "default", spec.spec_name)
    spec.files = files

    lib_dir = File.join(@tempdir, "default_gems", "lib")
    lib_dir.instance_variable_set(:@gem_prelude_index, lib_dir)
    Gem.instance_variable_set(:@default_gem_load_paths, [*Gem.send(:default_gem_load_paths), lib_dir])
    $LOAD_PATH.unshift(lib_dir)
    files.each do |file|
      write_file File.join(lib_dir, file) do |io|
        io.write "# #{file}"
      end
    end

    spec
  end

  ##
  # Creates a spec with +name+, +version+.  +deps+ can specify the dependency
  # or a +block+ can be given for full customization of the specification.

  def util_spec(name, version = 2, deps = nil, *files) # :yields: specification
    raise "deps or block, not both" if deps && block_given?

    spec = Gem::Specification.new do |s|
      s.platform    = Gem::Platform::RUBY
      s.name        = name
      s.version     = version
      s.author      = "A User"
      s.email       = "example@example.com"
      s.homepage    = "http://example.com"
      s.summary     = "this is a summary"
      s.description = "This is a test description"

      s.files.push(*files) unless files.empty?

      yield s if block_given?
    end

    if deps
      deps.keys.each do |n|
        spec.add_dependency n, (deps[n] || ">= 0")
      end
    end

    unless files.empty?
      write_file spec.spec_file do |io|
        io.write spec.to_ruby_for_cache
      end

      util_build_gem spec

      FileUtils.rm spec.spec_file
    end

    spec
  end

  ##
  # Creates a content-addressable spec for compact index testing. Requires
  # either +ruby_abi+ (sets +required_ruby_version+ to "~> X.Y.0") or an
  # explicit +required_ruby_version+. No gem file is built.

  def util_ca_spec(name, version, content_address, ruby_abi: nil, platform: "x86_64-linux", required_ruby_version: nil, &block)
    unless ruby_abi || required_ruby_version
      raise ArgumentError, "util_ca_spec requires either ruby_abi or required_ruby_version"
    end

    util_spec(name, version) do |s|
      s.platform = Gem::Platform.new(platform)
      s.content_address = content_address
      s.required_ruby_version = required_ruby_version || "~> #{ruby_abi}.0"
      yield(s) if block
    end
  end

  ##
  # Creates a gem with +name+, +version+ and +deps+.  The specification will
  # be yielded before gem creation for customization.  When +ruby_abi+ is set,
  # the gem is built using a content-addressable file name for that Ruby ABI.
  # The gem will be placed in <tt>File.join @tempdir, 'gems'</tt>.  The
  # specification and .gem file location are returned.

  def util_gem(name, version, deps = nil, ruby_abi: nil, &block)
    if deps
      block = proc do |s|
        deps.keys.each do |n|
          s.add_dependency n, (deps[n] || ">= 0")
        end
      end
    end

    spec = quick_gem(name, version, &block)

    built_gem_path = util_build_gem spec, ruby_abi: ruby_abi

    cache_file = File.join @tempdir, "gems", File.basename(built_gem_path)
    FileUtils.mkdir_p File.dirname cache_file
    FileUtils.mv built_gem_path, cache_file
    FileUtils.rm spec.spec_file

    spec.loaded_from = nil

    [spec, cache_file]
  end

  ##
  # Builds a platform gem and serves it through compact index as a
  # content-addressable gem. Returns the specification, gem path, and content
  # address.

  def util_setup_content_addressable_compact_index_gem(name, version, platform: "x86_64-linux", required_ruby_version: "~> #{Gem.ruby_abi}.0", &block)
    spec, gem_path = util_gem(name, version) do |s|
      s.platform = platform
      s.required_ruby_version = required_ruby_version
      yield(s) if block
    end

    content_address = Digest::SHA256.file(gem_path).hexdigest[0, 8]
    ca_gem_path = File.join(File.dirname(gem_path), "#{spec.name}-#{spec.version}-#{content_address}.gem")
    FileUtils.cp gem_path, ca_gem_path
    spec.content_address = content_address

    util_setup_compact_index spec
    @fetcher.data["#{@gem_repo}quick/Marshal.#{Gem.marshal_version}/#{spec.full_name}.gemspec.rz"] = util_zip(Marshal.dump(spec))
    add_to_fetcher spec, ca_gem_path
    Gem::SpecFetcher.fetcher = nil

    [spec, ca_gem_path, content_address]
  end

  ##
  # Gzips +data+.

  def util_gzip(data)
    out = StringIO.new

    Zlib::GzipWriter.wrap out do |io|
      io.write data
    end

    out.string
  end

  ##
  # Creates several default gems which all have a lib/code.rb file.  The gems
  # are not installed but are available in the cache dir.
  #
  # +@a1+:: gem a version 1, this is the best-described gem.
  # +@a2+:: gem a version 2
  # +@a3a:: gem a version 3.a
  # +@a_evil9+:: gem a_evil version 9, use this to ensure similarly-named gems
  #              don't collide with a.
  # +@b2+:: gem b version 2
  # +@c1_2+:: gem c version 1.2
  # +@pl1+:: gem pl version 1, this gem has a legacy platform of i386-linux.
  #
  # Additional +prerelease+ gems may also be created:
  #
  # +@a2_pre+:: gem a version 2.a
  # TODO: nuke this and fix tests. this should speed up a lot

  def util_make_gems(prerelease = false)
    @a1 = quick_gem "a", "1" do |s|
      s.files = %w[lib/code.rb]
      s.require_paths = %w[lib]
      s.date = Gem::Specification::TODAY - 86_400
      s.homepage = "http://a.example.com"
      s.email = %w[example@example.com example2@example.com]
      s.authors = %w[Example Example2]
      s.description = <<-DESC
This line is really, really long.  So long, in fact, that it is more than eighty characters long!  The purpose of this line is for testing wrapping behavior because sometimes people don't wrap their text to eighty characters.  Without the wrapping, the text might not look good in the RSS feed.

Also, a list:
  * An entry that\'s actually kind of sort
  * an entry that\'s really long, which will probably get wrapped funny.  That's ok, somebody wasn't thinking straight when they made it more than eighty characters.
      DESC
    end

    init = proc do |s|
      s.files = %w[lib/code.rb]
      s.require_paths = %w[lib]
    end

    @a2      = quick_gem("a", "2",      &init)
    @a3a     = quick_gem("a", "3.a",    &init)
    @a_evil9 = quick_gem("a_evil", "9", &init)
    @b2      = quick_gem("b", "2",      &init)
    @c1_2    = quick_gem("c", "1.2",    &init)
    @x       = quick_gem("x", "1",      &init)
    @dep_x   = quick_gem("dep_x", "1") do |s|
      s.files = %w[lib/code.rb]
      s.require_paths = %w[lib]
      s.add_dependency "x", ">= 1"
    end

    @pl1 = quick_gem "pl", "1" do |s| # l for legacy
      s.files = %w[lib/code.rb]
      s.require_paths = %w[lib]
      s.platform = Gem::Platform.new "i386-linux"
      s.instance_variable_set :@original_platform, "i386-linux"
    end

    if prerelease
      @a2_pre = quick_gem("a", "2.a", &init)
      write_file File.join(*%W[gems #{@a2_pre.original_name} lib code.rb])
      util_build_gem @a2_pre
    end

    write_file File.join(*%W[gems #{@a1.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@a2.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@a3a.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@a_evil9.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@b2.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@c1_2.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@pl1.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@x.original_name} lib code.rb])
    write_file File.join(*%W[gems #{@dep_x.original_name} lib code.rb])

    [@a1, @a2, @a3a, @a_evil9, @b2, @c1_2, @pl1, @x, @dep_x].each do |spec|
      util_build_gem spec
    end

    FileUtils.rm_r File.join(@gemhome, "gems", @pl1.original_name)
  end

  ##
  # Set the platform to +arch+

  def util_set_arch(arch)
    RbConfig::CONFIG["arch"] = arch
    platform = Gem::Platform.new arch

    Gem.instance_variable_set :@platforms, nil
    Gem::Platform.instance_variable_set :@local, nil

    yield if block_given?

    platform
  end

  ##
  # Add +spec+ to +@fetcher+ serving the data in the file +path+.
  # +repo+ indicates which repo to make +spec+ appear to be in.

  def add_to_fetcher(spec, path = nil, repo = @gem_repo)
    path ||= spec.cache_file
    @fetcher.data["#{@gem_repo}gems/#{spec.file_name}"] = read_binary(path)
  end

  ##
  # Sets up Gem::SpecFetcher to return information from the gems in +specs+.

  def util_setup_spec_fetcher(*specs)
    all_specs = Gem::Specification.to_a + specs
    Gem::Specification._resort! all_specs

    spec_fetcher = Gem::SpecFetcher.fetcher

    prerelease, all = all_specs.partition {|spec| spec.version.prerelease? }
    latest = Gem::Specification._latest_specs all_specs

    spec_fetcher.specs[@uri] = []
    all.each do |spec|
      spec_fetcher.specs[@uri] << spec.name_tuple
    end

    spec_fetcher.latest_specs[@uri] = []
    latest.each do |spec|
      spec_fetcher.latest_specs[@uri] << spec.name_tuple
    end

    spec_fetcher.prerelease_specs[@uri] = []
    prerelease.each do |spec|
      spec_fetcher.prerelease_specs[@uri] << spec.name_tuple
    end

    # HACK: for test_download_to_cache
    unless Gem::RemoteFetcher === @fetcher
      v = Gem.marshal_version

      specs = all.map(&:name_tuple)
      s_zip = util_gzip Marshal.dump Gem::NameTuple.to_basic specs

      latest_specs = latest.map(&:name_tuple)

      l_zip = util_gzip Marshal.dump Gem::NameTuple.to_basic latest_specs

      prerelease_specs = prerelease.map(&:name_tuple)
      p_zip = util_gzip Marshal.dump Gem::NameTuple.to_basic prerelease_specs

      @fetcher.data["#{@gem_repo}specs.#{v}.gz"]            = s_zip
      @fetcher.data["#{@gem_repo}latest_specs.#{v}.gz"]     = l_zip
      @fetcher.data["#{@gem_repo}prerelease_specs.#{v}.gz"] = p_zip

      write_marshalled_gemspecs(*all_specs)
    end

    nil # force errors
  end

  ##
  # Sets up the compact index API endpoints (versions, names and
  # info/NAME) for +specs+ on +@fetcher+.  +created_at+ maps spec
  # original names to ISO8601 timestamps emitted as compact index v2
  # metadata.  +checksums+ maps spec original names to the SHA256 digest
  # published for the gem file.

  def util_setup_compact_index(*specs, created_at: {}, checksums: {})
    by_name = Hash.new {|hash, name| hash[name] = [] }
    specs.each {|spec| by_name[spec.name] << spec }

    names_body = +"---\n"
    versions_body = +"created_at: 2026-01-01T00:00:00Z\n---\n"

    by_name.keys.sort.each do |name|
      info_body = +"---\n"
      by_name[name].each do |spec|
        info_body << util_compact_index_info_line(spec, created_at[spec.original_name], checksums[spec.original_name]) << "\n"
      end

      versions_list = by_name[name].map {|spec| spec.content_address ? "#{spec.version}-#{spec.content_address}" : spec.original_name.delete_prefix("#{spec.name}-") }.join(",")
      versions_body << "#{name} #{versions_list} #{Digest::MD5.hexdigest(info_body)}\n"
      names_body << "#{name}\n"

      @fetcher.data["#{@gem_repo}info/#{name}"] = util_compact_index_response(info_body)
    end

    versions_response = util_compact_index_response(versions_body)
    # Gem::Source#dependency_resolver_set probes this URL via fetch_path and
    # builds the info URL from the response uri
    versions_response.uri = Gem::URI("#{@gem_repo}versions")

    @fetcher.data["#{@gem_repo}versions"] = versions_response
    @fetcher.data["#{@gem_repo}names"] = util_compact_index_response(names_body)

    nil
  end

  ##
  # A compact index info file line for +spec+, including v2 metadata.

  def util_compact_index_info_line(spec, created_at = nil, checksum = nil)
    version = if spec.content_address
      "#{spec.version}-#{spec.content_address}"
    else
      spec.original_name.delete_prefix("#{spec.name}-")
    end

    dependencies = spec.runtime_dependencies.map do |dependency|
      "#{dependency.name}:#{util_compact_index_requirement(dependency.requirement)}"
    end.join(",")

    metadata = +"checksum:#{checksum || Digest::SHA256.hexdigest(spec.original_name)}"
    unless spec.required_ruby_version.nil? || spec.required_ruby_version.none?
      metadata << ",ruby:#{util_compact_index_requirement(spec.required_ruby_version)}"
    end
    unless spec.required_rubygems_version.nil? || spec.required_rubygems_version.none?
      metadata << ",rubygems:#{util_compact_index_requirement(spec.required_rubygems_version)}"
    end
    if spec.content_address
      metadata << ",platform:#{spec.platform}"
    end
    metadata << ",created_at:#{created_at}" if created_at

    "#{version} #{dependencies}|#{metadata}"
  end

  def util_compact_index_requirement(requirement)
    requirement.as_list.join("&")
  end

  def util_compact_index_response(body)
    Gem::HTTPResponseFactory.create(
      body: body,
      code: 200,
      msg: "OK",
      headers: {
        "ETag" => %("#{Digest::MD5.hexdigest(body)}"),
        "Repr-Digest" => "sha-256=:#{Digest::SHA256.base64digest(body)}:",
      }
    )
  end

  def write_marshalled_gemspecs(*all_specs)
    v = Gem.marshal_version

    all_specs.each do |spec|
      # For content-addressed specs the gemspec is fetched by its
      # content-addressed name, not its platform-suffixed name
      name_tuple = Gem::NameTuple.new(spec.name, spec.version, spec.original_platform,
                                      content_address: spec.content_address)
      path = "#{@gem_repo}quick/Marshal.#{v}/#{name_tuple.spec_name}.rz"
      data = Marshal.dump spec
      data_deflate = Zlib::Deflate.deflate data
      @fetcher.data[path] = data_deflate
    end
  end

  ##
  # Deflates +data+

  def util_zip(data)
    Zlib::Deflate.deflate data
  end

  def util_set_RUBY_VERSION(version, patchlevel, revision, description, engine = "ruby", engine_version = nil)
    if Gem.instance_variables.include? :@ruby_version
      Gem.send :remove_instance_variable, :@ruby_version
    end

    @ruby_version        = RUBY_VERSION
    @ruby_patchlevel     = RUBY_PATCHLEVEL
    @ruby_revision       = RUBY_REVISION
    @ruby_description    = RUBY_DESCRIPTION
    @ruby_engine         = RUBY_ENGINE
    @ruby_engine_version = RUBY_ENGINE_VERSION

    util_clear_RUBY_VERSION

    Object.const_set :RUBY_VERSION,        version
    Object.const_set :RUBY_PATCHLEVEL,     patchlevel
    Object.const_set :RUBY_REVISION,       revision
    Object.const_set :RUBY_DESCRIPTION,    description
    Object.const_set :RUBY_ENGINE,         engine
    Object.const_set :RUBY_ENGINE_VERSION, engine_version
  end

  ##
  # Pins the running Ruby to the first release of +ruby_abi+, so that the
  # "~> X.Y.0" requirement a content addressed gem pins its ABI with is
  # satisfied on a prerelease Ruby too. Pair with util_restore_RUBY_VERSION.

  def util_pin_ruby_to_abi(ruby_abi)
    util_set_RUBY_VERSION "#{ruby_abi}.0", 0, RUBY_REVISION, "ruby #{ruby_abi}.0"
  end

  def util_restore_RUBY_VERSION
    util_clear_RUBY_VERSION

    Object.const_set :RUBY_VERSION,        @ruby_version
    Object.const_set :RUBY_PATCHLEVEL,     @ruby_patchlevel
    Object.const_set :RUBY_REVISION,       @ruby_revision
    Object.const_set :RUBY_DESCRIPTION,    @ruby_description
    Object.const_set :RUBY_ENGINE,         @ruby_engine
    Object.const_set :RUBY_ENGINE_VERSION, @ruby_engine_version
  end

  def util_clear_RUBY_VERSION
    Object.send :remove_const, :RUBY_VERSION
    Object.send :remove_const, :RUBY_PATCHLEVEL
    Object.send :remove_const, :RUBY_REVISION
    Object.send :remove_const, :RUBY_DESCRIPTION
    Object.send :remove_const, :RUBY_ENGINE
    Object.send :remove_const, :RUBY_ENGINE_VERSION
  end

  ##
  # Returns whether or not we're on a version of Ruby built with VC++ versus
  # Cygwin, Mingw, etc.

  def self.vc_windows?
    RUBY_PLATFORM.match("mswin")
  end

  ##
  # see ::vc_windows?

  def vc_windows?
    self.class.vc_windows?
  end

  ##
  # Is this test being run on a version of Ruby built with mingw?

  def mingw_windows?
    RUBY_PLATFORM.match("mingw")
  end

  ##
  # Is this test being run on a ruby/ruby repository?
  #

  def ruby_repo?
    !ENV["GEM_COMMAND"].nil?
  end

  ##
  # Is this test running under Ruby::Box (RUBY_BOX=1)?

  def ruby_box_enabled?
    defined?(Ruby::Box) && Ruby::Box.enabled?
  end

  ##
  # Returns the make command that Gem::Ext::Builder uses. It comes from the
  # environment or from --with-make-prog at configure time, and otherwise is
  # 'nmake' for versions of Ruby built on MS Windows with VC++ and 'make' on
  # all other platforms, including Cygwin.

  def make_command
    ENV["MAKE"] || ENV["make"] ||
      RbConfig::CONFIG["configure_args"].to_s[/with-make-prog=(\w+)/, 1] ||
      (vc_windows? ? "nmake" : "make")
  end

  ##
  # Returns whether or not the make command is nmake.

  def nmake?
    /\bnmake/i.match?(make_command)
  end

  ##
  # Returns whether or not the nmake command could be found.

  def nmake_found?
    system("nmake /? 1>NUL 2>&1")
  end

  @@symlink_supported = nil

  # This is needed for Windows environment without symlink support enabled (the default
  # for non admin) to be able to skip test for features using symlinks.
  def symlink_supported?
    if @@symlink_supported.nil?
      begin
        File.symlink(File.join(@tempdir, "a"), File.join(@tempdir, "b"))
        File.readlink(File.join(@tempdir, "b"))
      rescue NotImplementedError, SystemCallError
        @@symlink_supported = false
      else
        @@symlink_supported = true
      ensure
        File.unlink(File.join(@tempdir, "b")) if File.symlink?(File.join(@tempdir, "b"))
      end
    end
    @@symlink_supported
  end

  # In case we're building docs in a background process, this method waits for
  # that process to exit (or if it's already been reaped, or never happened,
  # swallows the Errno::ECHILD error).
  def wait_for_child_process_to_exit
    Process.wait if Process.respond_to?(:fork)
  rescue Errno::ECHILD
  end

  ##
  # Allows the proper version of +rake+ to be used for the test.

  def build_rake_in(good = true)
    gem_ruby = Gem.ruby
    Gem.ruby = self.class.rubybin
    env_rake = ENV["rake"]
    rake = (good ? @@good_rake : @@bad_rake)
    ENV["rake"] = rake
    yield rake
  ensure
    Gem.ruby = gem_ruby
    if env_rake
      ENV["rake"] = env_rake
    else
      ENV.delete("rake")
    end
  end

  ##
  # Finds the path to the Ruby executable

  def self.rubybin
    ruby = ENV["RUBY"]
    return ruby if ruby
    ruby = "ruby"
    rubyexe = "#{ruby}#{RbConfig::CONFIG["EXEEXT"]}"

    3.times do
      if File.exist?(ruby) && File.executable?(ruby) && !File.directory?(ruby)
        return File.expand_path(ruby)
      end
      if File.exist?(rubyexe) && File.executable?(rubyexe)
        return File.expand_path(rubyexe)
      end
      ruby = File.join("..", ruby)
    end

    begin
      Gem.ruby
    rescue LoadError
      "ruby"
    end
  end

  def ruby_with_rubygems_in_load_path
    [Gem.ruby, "-I", rubygems_path]
  end

  def rubygems_path
    $LOAD_PATH.find {|p| p == File.dirname($LOADED_FEATURES.find {|f| f.end_with?("/rubygems.rb") }) }
  end

  def bundler_path
    $LOAD_PATH.find {|p| p == File.dirname($LOADED_FEATURES.find {|f| f.end_with?("/bundler.rb") }) }
  end

  def with_clean_path_to_ruby
    orig_ruby = Gem.ruby

    Gem.instance_variable_set :@ruby, nil

    yield
  ensure
    Gem.instance_variable_set :@ruby, orig_ruby
  end

  def with_internal_encoding(encoding)
    int_enc = Encoding.default_internal
    silence_warnings { Encoding.default_internal = encoding }

    yield
  ensure
    silence_warnings { Encoding.default_internal = int_enc }
  end

  def silence_warnings
    old_verbose = $VERBOSE
    $VERBOSE = false
    yield
  ensure
    $VERBOSE = old_verbose
  end

  # :nodoc:
  ##
  # Return the join path, with escaping backticks, dollars, and
  # double-quotes.  Unlike `shellescape`, equal-sign is not escaped.

  def self.escape_path(*path)
    path = File.join(*path)
    if %r{\A[-+:/=@,.\w]+\z}.match?(path)
      path
    else
      "\"#{path.gsub(/[`$"]/, '\\&')}\""
    end
  end

  @@good_rake = "#{rubybin} #{escape_path(__dir__, "good_rake.rb")}"
  @@bad_rake = "#{rubybin} #{escape_path(__dir__, "bad_rake.rb")}"

  ##
  # Construct a new Gem::Dependency.

  def dep(name, *requirements)
    Gem::Dependency.new name, *requirements
  end

  ##
  # Constructs a Gem::Resolver::DependencyRequest from a
  # Gem::Dependency +dep+, a +from_name+ and +from_version+ requesting the
  # dependency and a +parent+ DependencyRequest

  def dependency_request(dep, from_name, from_version, parent = nil)
    remote = Gem::Source.new @uri

    unless parent
      parent_dep = dep from_name, from_version
      parent = Gem::Resolver::DependencyRequest.new parent_dep, nil
    end

    spec = Gem::Resolver::IndexSpecification.new \
      nil, from_name, from_version, remote, Gem::Platform::RUBY
    activation = Gem::Resolver::ActivationRequest.new spec, parent

    Gem::Resolver::DependencyRequest.new dep, activation
  end

  ##
  # Constructs a new Gem::Requirement.

  def req(*requirements)
    return requirements.first if Gem::Requirement === requirements.first
    Gem::Requirement.create requirements
  end

  ##
  # Constructs a new Gem::Specification.

  def spec(name, version, &block)
    Gem::Specification.new name, v(version), &block
  end

  ##
  # Creates a SpecFetcher pre-filled with the gems or specs defined in the
  # block.
  #
  # Yields a +fetcher+ object that responds to +spec+ and +gem+.  +spec+ adds
  # a specification to the SpecFetcher while +gem+ adds both a specification
  # and the gem data to the RemoteFetcher so the built gem can be downloaded.
  #
  # If only the a-3 gem is supposed to be downloaded you can save setup
  # time by creating only specs for the other versions:
  #
  #   spec_fetcher do |fetcher|
  #     fetcher.spec 'a', 1
  #     fetcher.spec 'a', 2, 'b' => 3 # dependency on b = 3
  #     fetcher.gem 'a', 3 do |spec|
  #       # spec is a Gem::Specification
  #       # ...
  #     end
  #   end

  def spec_fetcher(repository = @gem_repo)
    Gem::TestCase::SpecFetcherSetup.declare self, repository do |spec_fetcher_setup|
      yield spec_fetcher_setup if block_given?
    end
  end

  ##
  # Construct a new Gem::Version.

  def v(string)
    Gem::Version.create string
  end

  ##
  # A vendor_gem is used with a gem dependencies file.  The gem created here
  # has no files, just a gem specification for the given +name+ and +version+.
  #
  # Yields the +specification+ to the block, if given

  def vendor_gem(name = "a", version = 1, &block)
    directory = File.join "vendor", name

    FileUtils.mkdir_p directory

    save_gemspec name, version, directory, &block
  end

  ##
  # create_gemspec creates gem specification in given +directory+ or '.'
  # for the given +name+ and +version+.
  #
  # Yields the +specification+ to the block, if given

  def save_gemspec(name = "a", version = 1, directory = ".")
    vendor_spec = Gem::Specification.new name, version do |specification|
      yield specification if block_given?
    end

    File.open File.join(directory, "#{name}.gemspec"), "w" do |io|
      io.write vendor_spec.to_ruby
    end

    [name, vendor_spec.version, directory]
  end

  ##
  # The StaticSet is a static set of gem specifications used for testing only.
  # It is available by requiring Gem::TestCase.

  class StaticSet < Gem::Resolver::Set
    ##
    # A StaticSet ignores remote because it has a fixed set of gems.

    attr_accessor :remote

    ##
    # Creates a new StaticSet for the given +specs+

    def initialize(specs)
      super()

      @specs = specs

      @remote = true
    end

    ##
    # Adds +spec+ to this set.

    def add(spec)
      @specs << spec
    end

    ##
    # Finds +dep+ in this set.

    def find_spec(dep)
      @specs.reverse_each do |s|
        return s if dep.matches_spec? s
      end
    end

    ##
    # Finds all gems matching +dep+ in this set.

    def find_all(dep)
      @specs.find_all {|s| dep.match? s, @prerelease }
    end

    ##
    # Loads a Gem::Specification from this set which has the given +name+,
    # version +ver+, +platform+.  The +source+ is ignored.

    def load_spec(name, ver, platform, source)
      dep = Gem::Dependency.new name, ver
      spec = find_spec dep

      Gem::Specification.new spec.name, spec.version do |s|
        s.platform = spec.platform
      end
    end

    def prefetch(reqs) # :nodoc:
    end
  end

  include Gem::PEMUtilities

  include Gem::PQCUtilities

  def omit_unless_support_pqc
    without_pqc_support do |message|
      omit message
    end
  end

  def omit_unless_support_ml_dsa_key
    omit "OpenSSL does not support ML-DSA" unless
      Gem::PQCUtilities.support_ml_dsa_key?
  end

  def omit_unless_support_ml_dsa_key_load
    omit "OpenSSL cannot load ML-DSA keys" unless
      Gem::PQCUtilities.support_ml_dsa_key_load?
  end

  def omit_unless_support_ml_dsa_cert
    omit "Ruby OpenSSL cannot sign a certificate with an ML-DSA key" unless
      Gem::PQCUtilities.support_ml_dsa_cert?
  end

  def omit_if_support_ml_dsa_cert
    omit "Ruby OpenSSL can sign a certificate with an ML-DSA key" if
      Gem::PQCUtilities.support_ml_dsa_cert?
  end

  def omit_if_support_ml_dsa_key
    omit "OpenSSL supports ML-DSA" if Gem::PQCUtilities.support_ml_dsa_key?
  end

  def omit_if_support_ml_dsa_key_load
    omit "OpenSSL loads ML-DSA keys" if
      Gem::PQCUtilities.support_ml_dsa_key_load?
  end
end

# https://github.com/seattlerb/minitest/blob/13c48a03d84a2a87855a4de0c959f96800100357/lib/minitest/mock.rb#L192
class Object
  def stub(name, val_or_callable, *block_args)
    new_name = "__minitest_stub__#{name}"

    metaclass = class << self; self; end

    if respond_to?(name) && !methods.map(&:to_s).include?(name.to_s)
      metaclass.send :define_method, name do |*args|
        super(*args)
      end
    end

    metaclass.send :alias_method, new_name, name

    metaclass.send :define_method, name do |*args, &blk|
      if val_or_callable.respond_to? :call
        val_or_callable.call(*args, &blk)
      else
        blk&.call(*block_args)
        val_or_callable
      end
    end

    metaclass.send(:ruby2_keywords, name)

    yield self
  ensure
    metaclass.send :undef_method, name
    metaclass.send :alias_method, name, new_name
    metaclass.send :undef_method, new_name
  end unless method_defined?(:stub) # lib/resolv/test_dns.rb also has the same method definition
end

require_relative "utilities"

# mise installed rubygems_plugin.rb to system wide `site_ruby` directory.
# This empty module avoid to call `mise` command.
module ReshimInstaller
  def self.reshim; end
end
