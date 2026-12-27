# frozen_string_literal: true

require_relative "helper"
require_relative "multifactor_auth_utilities"
require "rubygems"
require "rubygems/command"
require "rubygems/gemcutter_utilities"
require "rubygems/config_file"
require "rubygems/credential_store"

class TestGemGemcutterUtilities < Gem::TestCase
  def setup
    super

    credential_setup
    @fetcher = SignInFetcher.new

    # below needed for random testing, class property
    Gem.configuration.disable_default_gem_server = nil

    ENV["RUBYGEMS_HOST"] = nil
    ENV["GEM_HOST_OTP_CODE"] = nil
    Gem.configuration.rubygems_api_key = nil

    @cmd = Gem::Command.new "", "summary"
    @cmd.extend Gem::GemcutterUtilities
  end

  def teardown
    ENV["RUBYGEMS_HOST"] = nil
    ENV["GEM_HOST_OTP_CODE"] = nil
    Gem.configuration.rubygems_api_key = nil

    credential_teardown

    super
  end

  def test_key_option_does_not_reach_a_hosts_stored_key
    # --key names a key, the store is keyed by host. Letting one resolve the
    # other would hand a host's key to whatever host is being pushed to.
    Gem.configuration.credential_store = true

    with_fake_credential_store do
      Gem.configuration.set_api_key "https://internal.example.com", "internal-key"

      @cmd = Gem::Command.new "dummy", "dummy"
      @cmd.extend Gem::GemcutterUtilities
      @cmd.options[:key] = :"https://internal.example.com"
      @cmd.host = "https://public.example.com"

      use_ui @ui do
        assert_raise Gem::MockGemUi::TermError do
          @cmd.api_key
        end
      end

      assert_match(/No such API key/, @ui.error)
    end
  ensure
    Gem.configuration.credential_store = false
  end

  def test_alternate_key_alternate_host
    keys = {
      :rubygems_api_key => "KEY",
      "http://rubygems.engineyard.com" => "EYKEY",
    }

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
    end

    ENV["RUBYGEMS_HOST"] = "http://rubygems.engineyard.com"

    Gem.configuration.load_api_keys

    assert_equal "EYKEY", @cmd.api_key
  end

  def test_api_key_from_credential_store_takes_precedence_over_file
    Gem.configuration.credential_store = true

    with_fake_credential_store do |store|
      keys = { rubygems_api_key: "FILE-KEY" }

      File.open Gem.configuration.credentials_path, "w" do |f|
        f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
      end

      Gem.configuration.load_api_keys
      store.set(Gem::ConfigFile::CREDENTIAL_STORE_DEFAULT_ACCOUNT, "CREDENTIAL_STORE-KEY")

      assert_equal "CREDENTIAL_STORE-KEY", @cmd.api_key
    end
  ensure
    Gem.configuration.credential_store = false
  end

  def unreadable_credential_store
    backend = Class.new(Gem::FakeCredentialBackend) do
      def get(_service, _account)
        raise Errno::ENOENT, "security"
      end
    end.new

    Gem::CredentialStore.new(backend: backend)
  end

  def test_api_key_refuses_to_fall_back_when_the_hosts_key_cannot_be_read
    Gem.configuration.credential_store = true

    # Nothing here belongs to the third-party host, and the store will not say
    # whether it holds anything. Falling through to the RubyGems.org key would
    # hand it to that host.
    Gem::CredentialStore.instance = unreadable_credential_store

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml({ rubygems_api_key: "RUBYGEMS-ORG-KEY" })
    end
    Gem.configuration.load_api_keys

    ENV["RUBYGEMS_HOST"] = "http://rubygems.engineyard.com"

    assert_raise Gem::MockGemUi::TermError do
      use_ui(@ui) { @cmd.api_key }
    end

    assert_match(%r{no API key for http://rubygems\.engineyard\.com could be found}, @ui.error)
    refute_match(/RUBYGEMS-ORG-KEY/, @ui.error)
  ensure
    Gem::CredentialStore.reset!
    Gem.configuration.credential_store = false
  end

  def test_api_key_uses_the_hosts_file_key_when_the_store_cannot_be_read
    Gem.configuration.credential_store = true

    # The store is unreadable but this host has its own key on disk. That key
    # cannot leak anywhere, so there is nothing to stop for.
    Gem::CredentialStore.instance = unreadable_credential_store

    keys = {
      :rubygems_api_key => "RUBYGEMS-ORG-KEY",
      "http://rubygems.engineyard.com" => "EYKEY",
    }
    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
    end
    Gem.configuration.load_api_keys

    ENV["RUBYGEMS_HOST"] = "http://rubygems.engineyard.com"

    use_ui(@ui) { assert_equal "EYKEY", @cmd.api_key }
  ensure
    Gem::CredentialStore.reset!
    Gem.configuration.credential_store = false
  end

  def test_api_key_uses_the_default_hosts_file_key_when_the_store_cannot_be_read
    Gem.configuration.credential_store = true

    # The key is still in the credentials file, so the unreadable store cost
    # nothing. Stopping here would make every plain `gem push` fail.
    Gem::CredentialStore.instance = unreadable_credential_store

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml({ rubygems_api_key: "RUBYGEMS-ORG-KEY" })
    end
    Gem.configuration.load_api_keys

    use_ui(@ui) { assert_equal "RUBYGEMS-ORG-KEY", @cmd.api_key }
  ensure
    Gem::CredentialStore.reset!
    Gem.configuration.credential_store = false
  end

  def test_api_key_notices_a_failure_under_the_default_account_alone
    Gem.configuration.credential_store = true

    # Nothing is ever written under the default host's own name, so a read
    # there finds nothing and records no failure. The key lives under the
    # default account, and a refusal to read that one is the only signal
    # there will be.
    selective = Class.new(Gem::FakeCredentialBackend) do
      def get(service, account)
        raise Errno::ENOENT, "security" if account == Gem::ConfigFile::CREDENTIAL_STORE_DEFAULT_ACCOUNT

        super
      end
    end.new
    Gem::CredentialStore.instance = Gem::CredentialStore.new(backend: selective)

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml({})
    end
    Gem.configuration.load_api_keys

    assert_raise Gem::MockGemUi::TermError do
      use_ui(@ui) { @cmd.api_key }
    end
  ensure
    Gem::CredentialStore.reset!
    Gem.configuration.credential_store = false
  end

  def test_api_key_stops_rather_than_asking_for_a_password_when_the_store_is_all_there_is
    Gem.configuration.credential_store = true

    # The migrated case: the key lives only in the store, which will not
    # answer. Returning nil here reads as "not signed in" and sends the user
    # to a password prompt, downgrading key authentication to the account
    # password over a locked keychain.
    Gem::CredentialStore.instance = unreadable_credential_store

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml({})
    end
    Gem.configuration.load_api_keys

    assert_raise Gem::MockGemUi::TermError do
      use_ui(@ui) { @cmd.api_key }
    end

    assert_match(/credential store could not be read/, @ui.error)
  ensure
    Gem::CredentialStore.reset!
    Gem.configuration.credential_store = false
  end

  def test_api_key_prefers_the_hosts_file_key_over_the_stored_default_key
    Gem.configuration.credential_store = true

    with_fake_credential_store do |store|
      keys = {
        :rubygems_api_key => "FILE-DEFAULT-KEY",
        "http://rubygems.engineyard.com" => "EYKEY",
      }

      File.open Gem.configuration.credentials_path, "w" do |f|
        f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
      end

      ENV["RUBYGEMS_HOST"] = "http://rubygems.engineyard.com"
      Gem.configuration.load_api_keys
      store.set(Gem::ConfigFile::CREDENTIAL_STORE_DEFAULT_ACCOUNT, "RUBYGEMS-ORG-KEY")

      # Sending RUBYGEMS-ORG-KEY here would hand the RubyGems.org key to a
      # third-party host that has a key of its own.
      assert_equal "EYKEY", @cmd.api_key
    end
  ensure
    Gem.configuration.credential_store = false
  end

  def test_api_key_falls_back_to_file_when_no_credential_store_entry
    Gem.configuration.credential_store = true

    with_fake_credential_store do
      keys = { rubygems_api_key: "FILE-KEY" }

      File.open Gem.configuration.credentials_path, "w" do |f|
        f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
      end

      Gem.configuration.load_api_keys

      assert_equal "FILE-KEY", @cmd.api_key
    end
  ensure
    Gem.configuration.credential_store = false
  end

  def test_api_key
    keys = { rubygems_api_key: "KEY" }

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
    end

    Gem.configuration.load_api_keys

    assert_equal "KEY", @cmd.api_key
  end

  def test_api_key_for_host_with_trailing_slash
    host = "http://rubygems.engineyard.com/"

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml({ :rubygems_api_key => "KEY", host => "HOSTKEY" })
    end
    Gem.configuration.load_api_keys

    ENV["RUBYGEMS_HOST"] = host

    assert_equal "HOSTKEY", @cmd.api_key
  end

  def test_api_key_for_host_with_repeated_trailing_slashes
    spellings = ["", "/", "//", "///"].map {|slashes| "http://gems.example.com#{slashes}" }

    spellings.each do |saved|
      File.open Gem.configuration.credentials_path, "w" do |f|
        f.write Gem::ConfigFile.dump_with_rubygems_yaml({ rubygems_api_key: "KEY" })
      end
      Gem.configuration.set_api_key saved, "HOSTKEY"

      spellings.each do |host|
        @cmd.host = host
        assert_equal "HOSTKEY", @cmd.api_key, "#{host} with a key saved for #{saved}"
      end
    end
  end

  def test_api_key_added_in_memory_for_host_with_trailing_slash
    host = "http://rubygems.engineyard.com/"

    Gem.configuration.rubygems_api_key = "KEY"
    Gem.configuration.api_keys[host] = "HOSTKEY"

    ENV["RUBYGEMS_HOST"] = host

    assert_equal "HOSTKEY", @cmd.api_key
  end

  def test_api_key_added_in_memory_for_host_with_repeated_trailing_slashes
    Gem.configuration.rubygems_api_key = "KEY"
    Gem.configuration.api_keys["http://gems.example.com/"] = "HOSTKEY"

    @cmd.host = "http://gems.example.com//"

    assert_equal "HOSTKEY", @cmd.api_key
  end

  def test_api_key_override
    keys = { rubygems_api_key: "KEY", other: "OTHER" }

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
    end

    Gem.configuration.load_api_keys

    @cmd.add_key_option
    @cmd.handle_options %w[--key other]

    assert_equal "OTHER", @cmd.api_key
  end

  def test_api_key_for_host_with_double_underscore
    underscored = "http://my__gems.example.com"
    dotted = "http://my.gems.example.com"

    {
      { underscored => "UNDERSCORED", dotted => "DOTTED" } => { underscored => "UNDERSCORED", dotted => "DOTTED" },
      { underscored => "UNDERSCORED" } => { underscored => "UNDERSCORED", dotted => "KEY" },
      { dotted => "DOTTED" } => { underscored => "KEY", dotted => "DOTTED" },
    }.each do |keys, expected|
      File.open Gem.configuration.credentials_path, "w" do |f|
        f.write Gem::ConfigFile.dump_with_rubygems_yaml({ rubygems_api_key: "KEY" }.merge(keys))
      end
      Gem.configuration.load_api_keys

      expected.each do |host, key|
        @cmd.host = host
        assert_equal key, @cmd.api_key, "#{host} with #{keys}"
      end
    end
  end

  def test_host
    assert_equal "https://rubygems.org", @cmd.host
  end

  def test_host_RUBYGEMS_HOST
    ENV["RUBYGEMS_HOST"] = "https://other.example"

    assert_equal "https://other.example", @cmd.host
  end

  def test_host_RUBYGEMS_HOST_empty
    ENV["RUBYGEMS_HOST"] = ""

    assert_equal "https://rubygems.org", @cmd.host
  end

  def test_sign_in
    util_sign_in

    assert_match(/Enter your RubyGems.org credentials./, @sign_in_ui.output)
    assert @fetcher.last_request["authorization"]
    assert_match(/Signed in./, @sign_in_ui.output)

    credentials = load_yaml_file Gem.configuration.credentials_path
    assert_equal @fetcher.api_key, credentials[:rubygems_api_key]
  end

  def test_sign_in_with_host
    @fetcher = SignInFetcher.new(host: "http://example.com")
    util_sign_in

    assert_match "Enter your http://example.com credentials.",
                 @sign_in_ui.output
    assert @fetcher.last_request["authorization"]
    assert_match(/Signed in./, @sign_in_ui.output)

    credentials = load_yaml_file Gem.configuration.credentials_path
    assert_equal @fetcher.api_key, credentials["http://example.com"]
  end

  def test_sign_in_with_host_nil
    @fetcher = SignInFetcher.new(host: nil)
    util_sign_in(args: [nil])

    assert_match "Enter your RubyGems.org credentials.",
                 @sign_in_ui.output
    assert @fetcher.last_request["authorization"]
    assert_match(/Signed in./, @sign_in_ui.output)

    credentials = load_yaml_file Gem.configuration.credentials_path
    assert_equal @fetcher.api_key, credentials[:rubygems_api_key]
  end

  def test_sign_in_with_host_ENV
    @fetcher = SignInFetcher.new(host: "http://example.com")
    util_sign_in

    assert_match "Enter your http://example.com credentials.",
                 @sign_in_ui.output
    assert @fetcher.last_request["authorization"]
    assert_match(/Signed in./, @sign_in_ui.output)

    credentials = load_yaml_file Gem.configuration.credentials_path
    assert_equal @fetcher.api_key, credentials["http://example.com"]
  end

  def test_sign_in_skips_with_existing_credentials
    Gem.configuration.rubygems_api_key = @fetcher.api_key

    util_sign_in

    assert_match(/You are already signed in/, @sign_in_ui.output)
  end

  def test_sign_in_skips_with_key_override
    Gem.configuration.api_keys[:KEY] = "other"
    @cmd.options[:key] = :KEY
    util_sign_in

    assert_match(/You are already signed in/, @sign_in_ui.output)
  end

  def test_sign_in_with_other_credentials_doesnt_overwrite_other_keys
    other_api_key = "f46dbb18bb6a9c97cdc61b5b85c186a17403cdcbf"

    config = Hash[:other_api_key, other_api_key]

    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml(config)
    end
    util_sign_in

    assert_match(/Enter your RubyGems.org credentials./, @sign_in_ui.output)
    assert_match(/Signed in./, @sign_in_ui.output)

    credentials = load_yaml_file Gem.configuration.credentials_path
    assert_equal @fetcher.api_key, credentials[:rubygems_api_key]
    assert_equal other_api_key, credentials[:other_api_key]
  end

  def test_sign_in_with_bad_credentials
    @fetcher.respond_with_forbidden_api_key_response
    assert_raise Gem::MockGemUi::TermError do
      util_sign_in
    end

    assert_match(/Enter your RubyGems.org credentials./, @sign_in_ui.output)
    assert_match(/Access Denied./, @sign_in_ui.output)
  end

  def test_signin_with_env_otp_code
    ENV["GEM_HOST_OTP_CODE"] = "111111"

    util_sign_in

    assert_match "Signed in with API key:", @sign_in_ui.output
    assert_equal "111111", @fetcher.last_request["OTP"]
  end

  def test_sign_in_with_correct_otp_code
    @fetcher.respond_with_require_otp
    util_sign_in(extra_input: "111111\n")

    assert_match "You have enabled multi-factor authentication. Please enter OTP code.", @sign_in_ui.output
    assert_match "Code: ", @sign_in_ui.output
    assert_match "Signed in with API key:", @sign_in_ui.output
    assert_equal "111111", @fetcher.last_request["OTP"]
  end

  def test_sign_in_with_incorrect_otp_code
    response = "You have enabled multifactor authentication but your request doesn't have the correct OTP code. Please check it and retry."

    @fetcher.respond_with_unauthorized_api_key_response
    assert_raise Gem::MockGemUi::TermError do
      util_sign_in(extra_input: "111111\n")
    end

    assert_match "You have enabled multi-factor authentication. Please enter OTP code.", @sign_in_ui.output
    assert_match "Code: ", @sign_in_ui.output
    assert_match response, @sign_in_ui.output
    assert_equal "111111", @fetcher.last_request["OTP"]
  end

  def test_sign_in_with_webauthn_enabled
    server = Gem::MockTCPServer.new

    @fetcher.respond_with_require_otp
    @fetcher.respond_with_webauthn_url
    TCPServer.stub(:new, server) do
      Gem::GemcutterUtilities::WebauthnListener.stub(:listener_thread, Thread.new { Thread.current[:otp] = "Uvh6T57tkWuUnWYo" }) do
        util_sign_in
      end
    end

    assert_match "You have enabled multi-factor authentication. Please visit the following URL " \
      "to authenticate via security device. If you can't verify using WebAuthn but have OTP enabled, " \
      "you can re-run the gem signin command with the `--otp [your_code]` option.", @sign_in_ui.output
    assert_match @fetcher.webauthn_url_with_port(server.port), @sign_in_ui.output
    assert_match "You are verified with a security device. You may close the browser window.", @sign_in_ui.output
    assert_equal "Uvh6T57tkWuUnWYo", @fetcher.last_request["OTP"]
  end

  def test_sign_in_with_webauthn_enabled_with_error
    server = Gem::MockTCPServer.new
    error = Gem::WebauthnVerificationError.new("Something went wrong")

    @fetcher.respond_with_require_otp
    @fetcher.respond_with_webauthn_url
    error = assert_raise Gem::MockGemUi::TermError do
      TCPServer.stub(:new, server) do
        Gem::GemcutterUtilities::WebauthnListener.stub(:listener_thread, Thread.new { Thread.current[:error] = error }) do
          util_sign_in
        end
      end
    end
    assert_equal 1, error.exit_code

    assert_match "You have enabled multi-factor authentication. Please visit the following URL " \
      "to authenticate via security device. If you can't verify using WebAuthn but have OTP enabled, " \
      "you can re-run the gem signin command with the `--otp [your_code]` option.", @sign_in_ui.output
    assert_match @fetcher.webauthn_url_with_port(server.port), @sign_in_ui.output
    assert_match "ERROR:  Security device verification failed: Something went wrong", @sign_in_ui.error
    refute_match "You are verified with a security device. You may close the browser window.", @sign_in_ui.output
    refute_match "Signed in with API key:", @sign_in_ui.output
  end

  def test_sign_in_with_webauthn_enabled_with_polling
    server = Gem::MockTCPServer.new
    @fetcher.respond_with_require_otp
    @fetcher.respond_with_webauthn_url
    @fetcher.respond_with_webauthn_polling("Uvh6T57tkWuUnWYo")

    TCPServer.stub(:new, server) do
      util_sign_in
    end

    assert_match "You have enabled multi-factor authentication. Please visit the following URL " \
      "to authenticate via security device. If you can't verify using WebAuthn but have OTP enabled, " \
      "you can re-run the gem signin command with the `--otp [your_code]` option.", @sign_in_ui.output
    assert_match @fetcher.webauthn_url_with_port(server.port), @sign_in_ui.output
    assert_match "You are verified with a security device. You may close the browser window.", @sign_in_ui.output
    assert_equal "Uvh6T57tkWuUnWYo", @fetcher.last_request["OTP"]
  end

  def test_sign_in_with_webauthn_enabled_with_polling_failure
    server = Gem::MockTCPServer.new
    @fetcher.respond_with_require_otp
    @fetcher.respond_with_webauthn_url
    @fetcher.respond_with_webauthn_polling_failure

    assert_raise Gem::MockGemUi::TermError do
      TCPServer.stub(:new, server) do
        util_sign_in
      end
    end

    assert_match "You have enabled multi-factor authentication. Please visit the following URL " \
      "to authenticate via security device. If you can't verify using WebAuthn but have OTP enabled, " \
      "you can re-run the gem signin command with the `--otp [your_code]` option.", @sign_in_ui.output
    assert_match @fetcher.webauthn_url_with_port(server.port), @sign_in_ui.output
    assert_match "ERROR:  Security device verification failed: " \
      "The token in the link you used has either expired or been used already.", @sign_in_ui.error
  end

  def util_sign_in(args: [], extra_input: "")
    email             = "you@example.com"
    password          = "secret"

    ENV["RUBYGEMS_HOST"] = @fetcher.host
    Gem::RemoteFetcher.fetcher = @fetcher

    @sign_in_ui = Gem::MockGemUi.new("#{email}\n#{password}\n\n\n" + extra_input)

    use_ui @sign_in_ui do
      if args.length > 0
        @cmd.sign_in(*args)
      else
        @cmd.sign_in
      end
    end
  end

  def test_verify_api_key
    keys = { other: "a5fdbb6ba150cbb83aad2bb2fede64cf040453903" }
    File.open Gem.configuration.credentials_path, "w" do |f|
      f.write Gem::ConfigFile.dump_with_rubygems_yaml(keys)
    end
    Gem.configuration.load_api_keys

    assert_equal "a5fdbb6ba150cbb83aad2bb2fede64cf040453903",
                 @cmd.verify_api_key(:other)
  end

  def test_verify_missing_api_key
    assert_raise Gem::MockGemUi::TermError do
      @cmd.verify_api_key :missing
    end
  end

  class SignInFetcher < Gem::MultifactorAuthFetcher
    attr_reader :api_key

    def initialize(host: nil)
      super(host: host)
      @api_key = "a5fdbb6ba150cbb83aad2bb2fede64cf040453903"
      @data["#{@host}/api/v1/api_key"] = Gem::HTTPResponseFactory.create(body: @api_key, code: 200, msg: "OK")
      @data["#{@host}/api/v1/profile/me.yaml"] = Gem::HTTPResponseFactory.create(body: "mfa: disabled\n", code: 200, msg: "OK")
    end

    def respond_with_require_otp
      super("#{host}/api/v1/api_key", @api_key)
    end

    def respond_with_forbidden_api_key_response
      @data["#{host}/api/v1/api_key"] = Gem::HTTPResponseFactory.create(body: "Access Denied.", code: 403, msg: "Forbidden")
    end

    def respond_with_unauthorized_api_key_response
      response = "You have enabled multifactor authentication but your request doesn't have the correct OTP code. Please check it and retry."

      @data["#{host}/api/v1/api_key"] = Gem::HTTPResponseFactory.create(body: response, code: 401, msg: "Unauthorized")
    end
  end
end
