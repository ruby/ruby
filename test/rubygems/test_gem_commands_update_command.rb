# frozen_string_literal: true

require_relative "helper"
require "rubygems/commands/update_command"

class TestGemCommandsUpdateCommand < Gem::TestCase
  def setup
    super
    common_installer_setup

    @cmd = Gem::Commands::UpdateCommand.new

    @cmd.options[:document] = []

    @specs = spec_fetcher do |fetcher|
      fetcher.download "a", 1
      fetcher.download "a", 2
      fetcher.download "a", "3.a"
    end

    @a1_path  = @specs["a-1"].cache_file
    @a2_path  = @specs["a-1"].cache_file
    @a3a_path = @specs["a-3.a"].cache_file
  end

  def test_execute
    spec_fetcher do |fetcher|
      fetcher.download "a", 2
      fetcher.spec "a", 1
    end

    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift
    assert_empty out
  end

  def test_execute_content_addressable_compact_index_gem
    util_set_arch "x86_64-linux"

    release_ruby_version = Gem::Version.new("#{Gem.ruby_abi}.0")

    Gem.stub(:ruby_version, release_ruby_version) do
      spec_fetcher do |fetcher|
        fetcher.gem "ca_update", "0.9.0" do |s|
          s.platform = "x86_64-linux"
        end
      end

      _spec, _gem_path, content_address = util_setup_content_addressable_compact_index_gem(
        "ca_update",
        "1.0.0",
        platform: "x86_64-linux"
      )

      @cmd.options[:args] = %w[ca_update]

      use_ui @ui do
        @cmd.execute
      end

      out = @ui.output.split "\n"
      assert_equal "Updating installed gems", out.shift
      assert_equal "Updating ca_update", out.shift
      assert_equal "Gems updated: ca_update", out.shift
      assert_empty out

      assert_path_exist File.join(@gemhome, "specifications", Gem.ruby_abi, "ca_update-1.0.0-#{content_address}.gemspec")
    end
  end

  def test_execute_platform_compact_index_gem
    util_set_arch "x86_64-linux"

    spec_fetcher do |fetcher|
      fetcher.gem "platform_update", "0.9.0" do |s|
        s.platform = "x86_64-linux"
      end
    end

    spec, gem_path = util_gem "platform_update", "1.0.0" do |s|
      s.platform = "x86_64-linux"
    end
    util_setup_compact_index spec
    add_to_fetcher spec, gem_path
    Gem::SpecFetcher.fetcher = nil

    @cmd.options[:args] = %w[platform_update]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating platform_update", out.shift
    assert_equal "Gems updated: platform_update", out.shift
    assert_empty out

    assert_path_exist File.join(@gemhome, "specifications", "platform_update-1.0.0-x86_64-linux.gemspec")
  end

  def test_execute_compact_index
    spec_fetcher do |fetcher|
      fetcher.gem "b", 1
    end

    b2, b2_gem = util_gem "b", 2
    util_setup_compact_index b2
    add_to_fetcher b2, b2_gem

    # drop the in-memory tuples spec_fetcher pre-populated so the lookup
    # goes through Gem::Source#load_specs
    Gem::SpecFetcher.fetcher = nil

    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating b", out.shift
    assert_equal "Gems updated: b", out.shift
    assert_empty out

    assert_path_exist File.join(@gemhome, "specifications", "b-2.gemspec")
  end

  def util_cooldown_time(days_ago)
    (Time.now - days_ago * 86_400).utc.strftime("%Y-%m-%dT%H:%M:%SZ")
  end

  def util_setup_cooldown_repo(b2_created_at:, b3_created_at:)
    spec_fetcher do |fetcher|
      fetcher.gem "b", 1
    end

    b2, b2_gem = util_gem "b", 2
    b3, b3_gem = util_gem "b", 3
    util_setup_compact_index b2, b3, created_at: {
      "b-2" => b2_created_at,
      "b-3" => b3_created_at,
    }.compact
    add_to_fetcher b2, b2_gem
    add_to_fetcher b3, b3_gem

    # drop the in-memory tuples spec_fetcher pre-populated so the lookup
    # goes through Gem::Source#load_specs
    Gem::SpecFetcher.fetcher = nil
  end

  def test_execute_cooldown_falls_back_to_older_version
    util_setup_cooldown_repo b2_created_at: util_cooldown_time(30),
                             b3_created_at: util_cooldown_time(1)

    @cmd.options[:cooldown] = 7
    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating b", out.shift
    assert_equal "Gems updated: b", out.shift
    assert_equal "The following gem versions were skipped by the cooldown setting:", out.shift
    assert_equal "  * b 3 (available in 6 days), resolved 2 instead", out.shift
    assert_empty out

    assert_path_exist File.join(@gemhome, "specifications", "b-2.gemspec")
    assert_path_not_exist File.join(@gemhome, "specifications", "b-3.gemspec")
  end

  def test_execute_cooldown_skips_content_addressable_tuple
    util_set_arch "x86_64-linux"

    spec_fetcher do |fetcher|
      fetcher.gem "ca_cooldown", "1.0.0" do |s|
        s.platform = "x86_64-linux"
      end
    end

    ca_spec = util_ca_spec "ca_cooldown", "2.0.0", "abcdef12",
      ruby_abi: Gem.ruby_version.segments.first(2).join("."),
      platform: "x86_64-linux"
    util_setup_compact_index ca_spec, created_at: {
      ca_spec.original_name => util_cooldown_time(1),
    }
    Gem::SpecFetcher.fetcher = nil

    @cmd.options[:cooldown] = 7
    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Nothing to update", out.shift
    assert_equal "The following gem versions were skipped by the cooldown setting:", out.shift
    assert_match(/\A  \* ca_cooldown 2\.0\.0 \(available in \d+ days\), resolved 1\.0\.0 instead\z/, out.shift)
    assert_empty out
    assert_path_not_exist File.join(@gemhome, "specifications", "ca_cooldown-2.0.0-abcdef12.gemspec")
  end

  def test_execute_cooldown_all_new_versions_within_period
    util_setup_cooldown_repo b2_created_at: util_cooldown_time(1),
                             b3_created_at: util_cooldown_time(1)

    @cmd.options[:cooldown] = 7
    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Nothing to update", out.shift
    assert_equal "The following gem versions were skipped by the cooldown setting:", out.shift
    assert_equal "  * b 3 (available in 6 days), resolved 1 instead", out.shift
    assert_empty out
  end

  def test_execute_cooldown_missing_created_at_fails_open
    util_setup_cooldown_repo b2_created_at: nil, b3_created_at: nil

    @cmd.options[:cooldown] = 7
    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating b", out.shift
    assert_equal "Gems updated: b", out.shift
    assert_empty out

    assert_path_exist File.join(@gemhome, "specifications", "b-3.gemspec")
    assert_equal 1, @ui.error.scan("publish times").size
  end

  def util_setup_system_cooldown_repo
    spec_fetcher

    ru8, ru8_gem = util_gem "rubygems-update", 8 do |s|
      s.files = %w[setup.rb]
    end
    ru9, ru9_gem = util_gem "rubygems-update", 9 do |s|
      s.files = %w[setup.rb]
    end

    util_setup_compact_index ru8, ru9, created_at: {
      "rubygems-update-8" => util_cooldown_time(30),
      "rubygems-update-9" => util_cooldown_time(1),
    }
    add_to_fetcher ru8, ru8_gem
    add_to_fetcher ru9, ru9_gem

    Gem::SpecFetcher.fetcher = nil
  end

  def test_execute_system_cooldown
    util_setup_system_cooldown_repo

    @cmd.options[:args]     = []
    @cmd.options[:system]   = true
    @cmd.options[:cooldown] = 7

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 8", out.shift
    assert_equal "RubyGems system software updated", out.shift
    assert_equal "The following gem versions were skipped by the cooldown setting:", out.shift
    assert_equal "  * rubygems-update 9 (available in 6 days), resolved 8 instead", out.shift

    assert_empty out
  end

  def test_execute_multiple
    spec_fetcher do |fetcher|
      fetcher.download "a",  2
      fetcher.download "ab", 2

      fetcher.spec "a",  1
      fetcher.spec "ab", 1
    end

    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift
    assert_empty out
  end

  def test_execute_system
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 9", out.shift
    assert_equal "RubyGems system software updated", out.shift

    assert_empty out
  end

  def explain_system_update(*arguments)
    @cmd.handle_options ["--system", *arguments, "--explain"]
    @cmd.stub(:install_rubygems, ->(*) { flunk "preview ran the installer" }) do
      use_ui(@ui) { @cmd.execute }
    end
  end

  def test_explain_system_with_cooldown
    util_setup_system_cooldown_repo
    explain_system_update("--cooldown", "7")

    assert_equal "Gems to update:\n  rubygems-update-8\n", @ui.output
    assert_empty Gem::Specification.find_all_by_name("rubygems-update")
  end

  def test_explain_system_with_installed_updater
    spec_fetcher do |fetcher|
      fetcher.spec "rubygems-update", 8
    end

    explain_system_update("8", "--local")

    assert_equal "Gems to update:\n  rubygems-update-8\n", @ui.output
    assert_empty @ui.error
  end

  def test_explain_system_with_compatible_older_updater
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 9 do |s|
        s.required_ruby_version = "> 9"
      end
      fetcher.download "rubygems-update", 8
    end

    explain_system_update

    assert_equal "Gems to update:\n  rubygems-update-8\n", @ui.output
    assert_empty @ui.error
    assert_empty Gem::Specification.find_all_by_name("rubygems-update")
  end

  def test_explain_system_with_unavailable_version
    explain_system_update("9")

    assert_empty @ui.output
    assert_match(/Unable to resolve dependency:.*rubygems-update/, @ui.error)
  end

  def test_explain_system_at_latest
    assert_raise Gem::MockGemUi::SystemExitException do
      explain_system_update(Gem::VERSION)
    end

    assert_equal "Latest version already installed. Done.\n", @ui.output
    assert_empty @ui.error
  end

  def test_execute_system_at_latest
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", Gem::VERSION do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    assert_raise Gem::MockGemUi::SystemExitException do
      use_ui @ui do
        @cmd.execute
      end
    end

    out = @ui.output.split "\n"
    assert_equal "Latest version already installed. Done.", out.shift
    assert_empty out
  end

  def test_execute_system_when_latest_does_not_support_your_ruby
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
        s.required_ruby_version = "> 9"
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_empty out

    err = @ui.error.split "\n"
    assert_equal "ERROR:  Error installing rubygems-update:", err.shift
    assert_equal "\trubygems-update-9 requires Ruby version > 9. The current ruby version is #{Gem.ruby_version}.", err.shift
    assert_empty err
  end

  def test_execute_system_when_latest_does_not_support_your_ruby_but_previous_one_does
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
        s.required_ruby_version = "> 9"
      end

      fetcher.download "rubygems-update", 8 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    use_ui @ui do
      @cmd.execute
    end

    err = @ui.error.split "\n"
    assert_empty err

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 8", out.shift
    assert_equal "RubyGems system software updated", out.shift
    assert_empty out
  end

  def test_execute_system_multiple
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 8 do |s|
        s.files = %w[setup.rb]
      end

      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 9", out.shift
    assert_equal "RubyGems system software updated", out.shift

    assert_empty out
  end

  def test_execute_system_update_installed
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 8 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    @cmd.execute

    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd = Gem::Commands::UpdateCommand.new
    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 9", out.shift
    assert_equal "RubyGems system software updated", out.shift

    assert_empty out
  end

  def test_execute_system_update_installed_in_non_default_gem_path
    rubygems_update_spec = Gem::Specification.new do |s|
      s.name        = "rubygems-update"
      s.version     = "9"
      s.author      = "A User"
      s.email       = "example@example.com"
      s.homepage    = "http://example.com"
      s.summary     = "this is a summary"
      s.description = "This is a test description"

      write_file File.join(@tempdir, "setup.rb")

      s.files += %w[setup.rb]
    end

    util_setup_spec_fetcher rubygems_update_spec

    rubygems_update_package = Gem::Package.build rubygems_update_spec

    gemhome2 = "#{@gemhome}2"

    Gem::Installer.at(rubygems_update_package, install_dir: gemhome2).install

    Gem.use_paths @gemhome, [gemhome2, @gemhome]

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 9", out.shift
    assert_equal "RubyGems system software updated", out.shift

    assert_empty out
  end

  def test_execute_system_specific
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 8 do |s|
        s.files = %w[setup.rb]
      end

      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = "8"

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 8", out.shift
    assert_equal "RubyGems system software updated", out.shift

    assert_empty out
  end

  def test_execute_system_specific_older_than_minimum_supported_rubygems
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", "2.5.1" do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = "2.5.1"

    oldest_version_mod = Module.new do
      def oldest_supported_version
        Gem::Version.new("2.5.2")
      end
      private :oldest_supported_version
    end

    @cmd.extend(oldest_version_mod)

    assert_raise Gem::MockGemUi::TermError do
      use_ui @ui do
        @cmd.execute
      end
    end

    assert_empty @ui.output
    assert_equal "ERROR:  rubygems 2.5.1 is not supported on #{RUBY_VERSION}. The oldest version supported by this ruby is 2.5.2\n", @ui.error
  end

  def test_execute_system_specific_older_than_3_2_removes_plugins_dir
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 3.1 do |s|
        s.files = %w[setup.rb]
      end
    end

    oldest_version_mod = Module.new do
      def oldest_supported_version
        Gem::Version.new("2.5.2")
      end
      private :oldest_supported_version
    end

    @cmd.extend(oldest_version_mod)

    @cmd.options[:args]          = []
    @cmd.options[:system]        = "3.1"

    FileUtils.mkdir_p Gem.plugindir
    write_file File.join(Gem.plugindir, "a_plugin.rb")

    @cmd.execute

    assert_path_not_exist Gem.plugindir, "Plugins folder not removed when updating rubygems to pre-3.2"
  end

  def test_execute_system_specific_newer_than_or_equal_to_3_2_leaves_plugins_dir_alone
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", "3.2.a" do |s|
        s.files = %w[setup.rb]
      end
    end

    oldest_version_mod = Module.new do
      def oldest_supported_version
        Gem::Version.new("2.5.2")
      end
      private :oldest_supported_version
    end

    @cmd.extend(oldest_version_mod)

    @cmd.options[:args]          = []
    @cmd.options[:system]        = "3.2.a"

    FileUtils.mkdir_p Gem.plugindir
    plugin_file = File.join(Gem.plugindir, "a_plugin.rb")
    write_file plugin_file

    @cmd.execute

    assert_path_exist Gem.plugindir, "Plugin folder removed when updating rubygems to post-3.2"
    assert_path_exist plugin_file, "Plugin removed when updating rubygems to post-3.2"
  end

  def test_execute_system_specifically_to_latest_version
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 8 do |s|
        s.files = %w[setup.rb]
      end

      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = "9"

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Installing RubyGems 9", out.shift
    assert_equal "RubyGems system software updated", out.shift

    assert_empty out
  end

  def test_execute_system_with_gems
    @cmd.options[:args]          = %w[gem]
    @cmd.options[:system]        = true

    assert_raise Gem::MockGemUi::TermError do
      use_ui @ui do
        @cmd.execute
      end
    end

    assert_empty @ui.output
    assert_equal "ERROR:  Gem names are not allowed with the --system option\n",
                 @ui.error
  end

  def test_execute_system_with_disabled_update
    old_disable_system_update_message = Gem.disable_system_update_message
    Gem.disable_system_update_message = "Please use package manager instead."

    @cmd.options[:args] = []
    @cmd.options[:system] = true

    assert_raise Gem::MockGemUi::TermError do
      use_ui @ui do
        @cmd.execute
      end
    end

    assert_empty @ui.output
    assert_equal "ERROR:  Please use package manager instead.\n", @ui.error
  ensure
    Gem.disable_system_update_message = old_disable_system_update_message
  end

  # The other style of `gem update --system` tests don't actually run
  # setup.rb, so we just check that setup.rb gets the `--silent` flag.
  def test_execute_system_silent_passed_to_setuprb
    @cmd.options[:args] = []
    @cmd.options[:system] = true
    @cmd.options[:silent] = true

    assert_equal true, @cmd.update_rubygems_arguments.include?("--silent")
  end

  def test_execute_system_silent
    spec_fetcher do |fetcher|
      fetcher.download "rubygems-update", 9 do |s|
        s.files = %w[setup.rb]
      end
    end

    @cmd.options[:args]          = []
    @cmd.options[:system]        = true
    @cmd.options[:silent]        = true

    use_ui @ui do
      @cmd.execute
    end

    assert_empty @ui.output
  end

  # before:
  #   a1 -> c1.2
  # after:
  #   a2 -> b2 # new dependency
  #   a2 -> c2

  def test_execute_dependencies
    spec_fetcher do |fetcher|
      fetcher.download "a", 2, "b" => 2, "c" => 2
      fetcher.download "b", 2
      fetcher.download "c", 2

      fetcher.spec "a", 1, "c" => "1.2"
      fetcher.spec "c", "1.2"
    end

    Gem::Specification.reset

    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a b c",
                 out.shift

    assert_empty out
  end

  def test_execute_rdoc
    spec_fetcher do |fetcher|
      fetcher.download "a", 2
      fetcher.spec "a", 1
    end

    Gem.done_installing(&Gem::RDoc.method(:generation_hook))

    @cmd.options[:document] = %w[rdoc ri]

    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    wait_for_child_process_to_exit

    a2 = @specs["a-2"]

    assert_path_exist File.join(a2.doc_dir, "rdoc")
  end if defined?(Gem::RDoc) && !Gem.rdoc_hooks_defined_via_plugin?

  def test_execute_named
    spec_fetcher do |fetcher|
      fetcher.download "a", 2

      fetcher.spec "a", 1
    end

    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift

    assert_empty out
  end

  def test_execute_named_signed_gem
    pend "openssl is missing" unless Gem::HAVE_OPENSSL && !Gem.java_platform?

    util_test_execute_named_signed_gem(
      RSA3072_PRIVATE_KEY_FILE, RSA3072_PUBLIC_CERT_FILE, RSA3072_PUBLIC_CERT
    )
  end

  def test_execute_named_signed_gem_ml_dsa_65
    pend "openssl is missing" unless Gem::HAVE_OPENSSL && !Gem.java_platform?

    omit_unless_support_ml_dsa_key_load

    util_test_execute_named_signed_gem(
      ML_DSA_65_PRIVATE_KEY_FILE, ML_DSA_65_PUBLIC_CERT_FILE,
      ML_DSA_65_PUBLIC_CERT
    )
  end

  def test_execute_named_signed_gem_ml_dsa_65_without_ml_dsa_support
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    omit_if_support_ml_dsa_key_load

    Gem::Security::SigningPolicy.stub(:verify, true) do
      spec_fetcher do |fetcher|
        fetcher.download "a", 2 do |s|
          s.signing_key = PRIVATE_KEY
          s.cert_chain = [ML_DSA_65_PUBLIC_CERT_FILE]
        end

        fetcher.spec "a", 1
      end
    end

    @cmd.options[:args] = %w[a]
    @cmd.options[:security_policy] = Gem::Security::HighSecurity

    use_ui @ui do
      e = assert_raise Gem::Security::Exception do
        @cmd.execute
      end

      assert_match(
        /^certificate verification failed: .+ ML-DSA requires OpenSSL >= 3\.5/,
        e.message
      )
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift

    assert_empty out
  end

  def util_test_execute_named_signed_gem(key_file, cert_file, cert)
    spec_fetcher do |fetcher|
      fetcher.download "a", 2 do |s|
        s.signing_key = key_file
        s.cert_chain = [cert_file]
      end

      fetcher.spec "a", 1
    end

    Gem::Security.trust_dir.trust_cert cert

    @cmd.options[:args] = %w[a]
    @cmd.options[:security_policy] = Gem::Security::HighSecurity

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift

    assert_empty out
  end

  def test_execute_named_some_up_to_date
    spec_fetcher do |fetcher|
      fetcher.download "a", 2
      fetcher.spec "a", 1

      fetcher.spec "b", 2
    end

    @cmd.options[:args] = %w[a b]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems",    out.shift
    assert_equal "Updating a",                 out.shift
    assert_equal "Gems updated: a",            out.shift
    assert_equal "Gems already up-to-date: b", out.shift

    assert_empty out
  end

  def test_execute_named_up_to_date
    spec_fetcher do |fetcher|
      fetcher.spec "a", 2
    end

    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Nothing to update", out.shift
    assert_equal "Gems already up-to-date: a", out.shift

    assert_empty out
  end

  def test_execute_named_up_to_date_prerelease
    spec_fetcher do |fetcher|
      fetcher.download "a", "3.a"

      fetcher.gem "a", 2
    end

    @cmd.options[:args] = %w[a]
    @cmd.options[:prerelease] = true

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift

    assert_empty out
  end

  def test_execute_up_to_date
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    @cmd.options[:args] = []

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Nothing to update", out.shift

    assert_empty out
  end

  def test_execute_user_install
    a = util_spec "a", 1
    b = util_spec "b", 1
    install_gem_user(a)
    install_gem(b)

    @cmd.handle_options %w[--user-install]

    use_ui @ui do
      @cmd.execute
    end

    installer = @cmd.installer
    user_install = installer.instance_variable_get :@user_install

    assert user_install, "user_install must be set on the installer"

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift
    assert_empty out
  end

  def test_execute_user_install_with_dependency_in_system_dir
    spec_fetcher do |fetcher|
      fetcher.download "b", 1
      fetcher.download "a", 2 do |s|
        s.add_dependency "b", ">= 1"
      end
    end

    b = util_spec "b", 1
    a = util_spec("a", 1) {|s| s.add_dependency "b", ">= 1" }
    install_gem b
    install_gem_user a

    @cmd.handle_options %w[--user-install]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Updating a", out.shift
    assert_equal "Gems updated: a", out.shift
    assert_empty out

    assert_path_not_exist File.join(Gem.user_dir, "specifications", "b-1.gemspec")
  end

  def test_highest_installed_gems_user_install_with_unresolved_deps
    a = util_spec "a", 1
    b = util_spec "b", 1
    install_gem_user a
    install_gem b

    Gem::Specification.unresolved_deps["b"] = Gem::Dependency.new("b", ">= 0")
    @cmd.handle_options %w[--user-install]

    hig = nil
    capture_output do
      hig = @cmd.highest_installed_gems
    end

    assert_equal %w[a], hig.keys
  end

  def test_fetch_remote_gems
    specs = spec_fetcher do |fetcher|
      fetcher.gem "a", 1
      fetcher.gem "a", 2
    end

    expected = [
      [Gem::NameTuple.new("a", v(2), Gem::Platform::RUBY),
       Gem::Source.new(@gem_repo)],
    ]

    assert_equal expected, @cmd.fetch_remote_gems(specs["a-1"])
  end

  def test_fetch_remote_gems_error
    Gem.sources.replace %w[http://nonexistent.example]

    assert_raise Gem::RemoteFetcher::FetchError do
      @cmd.fetch_remote_gems @specs["a-1"]
    end
  end

  def test_fetch_remote_gems_mismatch
    platform = Gem::Platform.new "x86-freebsd9"

    specs = spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.spec "a", 2

      fetcher.spec "a", 2 do |s|
        s.platform = platform
      end
    end

    expected = [
      [Gem::NameTuple.new("a", v(2), Gem::Platform::RUBY),
       Gem::Source.new(@gem_repo)],
    ]

    assert_equal expected, @cmd.fetch_remote_gems(specs["a-1"])
  end

  def test_fetch_remote_gems_prerelease
    specs = spec_fetcher do |fetcher|
      fetcher.gem "a", 1
      fetcher.gem "a", 2
      fetcher.gem "a", "3.a"
    end

    @cmd.options[:prerelease] = true

    expected = [
      [Gem::NameTuple.new("a", v(2), Gem::Platform::RUBY),
       Gem::Source.new(@gem_repo)],
      [Gem::NameTuple.new("a", v("3.a"), Gem::Platform::RUBY),
       Gem::Source.new(@gem_repo)],
    ]

    assert_equal expected, @cmd.fetch_remote_gems(specs["a-1"])
  end

  def test_pass_down_the_job_option_to_make
    gemspec = nil

    spec_fetcher do |fetcher|
      fetcher.download "a", 3 do |spec|
        gemspec = spec

        extconf_path = "#{spec.gem_dir}/extconf.rb"

        write_file(extconf_path) do |io|
          io.puts "require 'mkmf'"
          # Force the build to fail at the make stage so the build log is
          # written. The make command line (including -j) is recorded there.
          io.puts "File.write('a.c', '#error forced build failure for test')"
          io.puts "create_makefile '#{spec.name}'"
        end

        spec.extensions = "extconf.rb"
      end

      fetcher.gem "a", 2
    end

    use_ui @ui do
      @cmd.invoke("a", "-j2")
    end

    gem_make_out = File.read(File.join(gemspec.build_info_dir, "#{gemspec.full_name}.gem_make.out"))
    if nmake?
      refute_includes(gem_make_out, " -j2")
    else
      assert_includes(gem_make_out, "make -j2")
    end
  end

  def test_handle_options_system
    @cmd.handle_options %w[--system]

    expected = {
      args: [],
      document: %w[ri],
      force: false,
      system: true,
    }

    assert_equal expected, @cmd.options
  end

  def test_handle_options_system_non_version
    assert_raise ArgumentError do
      @cmd.handle_options %w[--system non-version]
    end
  end

  def test_handle_options_system_specific
    @cmd.handle_options %w[--system 1.3.7]

    expected = {
      args: [],
      document: %w[ri],
      force: false,
      system: "1.3.7",
    }

    assert_equal expected, @cmd.options
  end

  def test_update_gem_prerelease
    spec_fetcher do |fetcher|
      fetcher.spec "a", "1.a"
      fetcher.gem  "a", "1.b"
    end

    @cmd.update_gem "a", Gem::Requirement.new("= 1.b")

    refute_empty @cmd.updated

    assert @cmd.installer.instance_variable_get :@prerelease
  end

  def test_update_gem_unresolved_dependency
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.gem  "a", 2 do |s|
        s.add_dependency "b", ">= 2"
      end

      fetcher.spec "b", 1
    end

    @cmd.update_gem "a"

    assert_empty @cmd.updated
  end

  # When the running Ruby lives under a path containing whitespace, Gem.ruby
  # returns a quoted string. That quoting must not leak into the argv passed to
  # the non-shell `system` call that runs setup.rb, or the interpreter can't be
  # found and `gem update --system` fails to spawn.
  def test_install_rubygems_unquotes_ruby
    version = Gem::Version.new("99.0.0")
    update_dir = File.join @tempdir, "gems", "rubygems-update-#{version}"
    FileUtils.mkdir_p update_dir

    spec = Struct.new(:version, :base_dir).new(version, @tempdir)

    captured = nil
    @cmd.define_singleton_method(:system) do |*args|
      captured = args
      true
    end

    @cmd.options[:silent] = true

    Gem.stub(:ruby, '"/path with space/bin/ruby"') do
      @cmd.install_rubygems(spec)
    end

    refute_nil captured, "setup.rb should have been spawned"
    assert_equal "/path with space/bin/ruby", captured.first
    refute_includes captured.first, '"'
    assert_includes captured, "--disable-gems"
    assert_includes captured, "setup.rb"
  end

  def test_install_rubygems_fails_when_setup_fails
    version = Gem::Version.new("99.0.0")
    update_dir = File.join @tempdir, "gems", "rubygems-update-#{version}"
    FileUtils.mkdir_p update_dir

    spec = Struct.new(:version, :base_dir).new(version, @tempdir)

    @cmd.define_singleton_method(:system) {|*| false }

    e = assert_raise Gem::MockGemUi::TermError do
      use_ui @ui do
        @cmd.install_rubygems(spec)
      end
    end

    assert_equal 1, e.exit_code
    assert_equal "Installing RubyGems 99.0.0\n", @ui.output
    assert_equal "ERROR:  RubyGems 99.0.0 could not be installed\n", @ui.error
  end

  def test_update_rubygems_arguments
    @cmd.options[:system] = true

    arguments = @cmd.update_rubygems_arguments

    assert_equal "--prefix",           arguments.shift
    assert_equal Gem.prefix,           arguments.shift
    assert_equal "--no-document",      arguments.shift
    assert_equal "--previous-version", arguments.shift
    assert_equal Gem::VERSION,         arguments.shift
    assert_empty arguments
  end

  def test_update_rubygems_arguments_env_shebang
    @cmd.handle_options %w[--system --env-shebang]

    assert_includes @cmd.update_rubygems_arguments, "--env-shebang"
  end

  def test_update_rubygems_arguments_env_shebang_from_config
    orig_specific_extra_args = Gem::Command.specific_extra_args_hash.dup
    Gem::Command.add_specific_extra_args "update", %w[--env-shebang]

    @cmd.handle_options %w[--system]

    assert_equal true, @cmd.options[:env_shebang]
    arguments = @cmd.update_rubygems_arguments
    refute_includes arguments, "--env-shebang"
    refute_includes arguments, "--no-env-shebang"
  ensure
    Gem::Command.specific_extra_args_hash = orig_specific_extra_args
  end

  def test_update_rubygems_arguments_no_env_shebang_overrides_config
    orig_specific_extra_args = Gem::Command.specific_extra_args_hash.dup
    Gem::Command.add_specific_extra_args "update", %w[--env-shebang]

    @cmd.handle_options %w[--system --no-env-shebang]

    assert_equal false, @cmd.options[:env_shebang]
    assert_includes @cmd.update_rubygems_arguments, "--no-env-shebang"
  ensure
    Gem::Command.specific_extra_args_hash = orig_specific_extra_args
  end

  def test_explain
    spec_fetcher do |fetcher|
      fetcher.download "a", 2
      fetcher.spec "a", 1
    end

    @cmd.options[:explain] = true
    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"

    assert_equal "Gems to update:", out.shift
    assert_equal "  a-2", out.shift
    assert_empty out
  end

  def test_explain_platform_local
    local = Gem::Platform.local
    spec_fetcher do |fetcher|
      fetcher.download "a", 2

      fetcher.download "a", 2 do |s|
        s.platform = local
      end

      fetcher.spec "a", 1
    end

    @cmd.options[:explain] = true
    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"

    assert_equal "Gems to update:", out.shift
    assert_equal "  a-2-#{local}", out.shift
    assert_empty out
  end

  def test_explain_platform_ruby
    local = Gem::Platform.local
    spec_fetcher do |fetcher|
      fetcher.download "a", 2

      fetcher.download "a", 2 do |s|
        s.platform = local
      end

      fetcher.spec "a", 1
    end

    # equivalent to --platform=ruby
    Gem.platforms = [Gem::Platform::RUBY]

    @cmd.options[:explain] = true
    @cmd.options[:args] = %w[a]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"

    assert_equal "Gems to update:", out.shift
    assert_equal "  a-2", out.shift
    assert_empty out
  end

  def test_execute_named_not_installed_and_no_update
    spec_fetcher do |fetcher|
      fetcher.spec "a", 2
    end

    @cmd.options[:args] = %w[a b]

    use_ui @ui do
      @cmd.execute
    end

    out = @ui.output.split "\n"
    assert_equal "Updating installed gems", out.shift
    assert_equal "Nothing to update", out.shift
    assert_equal "Gems already up-to-date: a", out.shift
    assert_equal "Gems not currently installed: b", out.shift

    assert_empty out
  end
end
