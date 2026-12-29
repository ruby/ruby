# frozen_string_literal: true

require "psych"
require "bundler/vendored_fileutils"
require "bundler/vendored_uri"
require "digest"

if File.expand_path(__FILE__) =~ %r{([^\w/\.:\-])}
  abort "The bundler specs cannot be run from a path that contains special characters (particularly #{$1.inspect})"
end

# Bundler CLI will have different help text depending on whether any of these
# variables is set, since the `-e` flag `bundle gem` with require an explicit
# value if they are not set, but will use their value by default if set. So make
# sure they are `nil` before loading bundler to get a consistent help text,
# since some tests rely on that.
ENV["EDITOR"] = nil
ENV["VISUAL"] = nil
ENV["BUNDLER_EDITOR"] = nil
require "bundler"

require_relative "support/builders"
require_relative "support/checksums"
require_relative "support/content_addressable"
require_relative "support/expect"
require_relative "support/fake_server"
require_relative "support/helpers"
require_relative "support/in_process"
require_relative "support/indexes"
require_relative "support/locking"
require_relative "support/matchers"
require_relative "support/permissions"
require_relative "support/platforms"
require_relative "support/recording_ui"
require_relative "support/stubs"
require_relative "support/test_case"

begin
  raise LoadError if File.exist?(File.expand_path("../../lib/bundler/bundler.gemspec", __dir__))

  require "simplecov"

  SimpleCov.start do
    command_name "bundler:#{Process.pid}"
    root File.expand_path("..", __dir__)
    coverage_dir File.expand_path("../coverage", __dir__)

    skip "/spec/"
    skip "/test/"
    skip "/lib/rubygems/"
    skip "/lib/bundler/vendor/"
    skip "/tool/"
    skip "/tmp/"
    skip ".gemspec"
  end

  SimpleCov.print_error_status = false

  # Only merge this process result into the resultset. Parallel workers share a
  # coverage directory, so the report is formatted once by `rake coverage:report`.
  SimpleCov.at_exit { SimpleCov.result }
rescue LoadError
  # SimpleCov is not installed
end

$debug = false

module Gem
  def self.ruby=(ruby)
    @ruby = ruby
  end
end

# The helpers and hooks of all examples.
Spec::ExampleGroup.class_eval do
  include Spec::Builders
  include Spec::Checksums
  include Spec::ContentAddressable
  include Spec::FakeServer
  include Spec::Helpers
  include Spec::InProcess
  include Spec::Indexes
  include Spec::Locking
  include Spec::Matchers
  include Spec::Path
  include Spec::Platforms
  include Spec::Permissions
  include Spec::Shards
  include Spec::Stubs

  before do |example|
    skip_if_root if example.metadata[:permissions]
    bundle_config "simulate_version #{example.metadata[:bundler]}" if example.metadata[:bundler]
    @subprocess = true if example.metadata[:subprocess]
  end

  # Runs after the hooks of the example groups, which can rely on the stubs.
  after { Spec::Stubs.restore }

  around do |example|
    default_system_gems

    with_gem_path_as(system_gem_path) do
      Bundler.ui.silence { example.run }

      all_output = all_commands_output
      if example.exception && !all_output.empty?
        message = all_output + "\n" + example.exception.message
        (class << example.exception; self; end).send(:define_method, :message) do
          message
        end
      end
    end
  ensure
    stop_fake_server
    reset!
  end
end

Test::Unit.at_start do
  Gem.ruby = ENV["RUBY"] if ENV["RUBY"]

  require_relative "support/rubygems_ext"
  Spec::Rubygems.test_setup

  # Disable retry delays in tests to speed them up
  Bundler::Retry.default_base_delay = 0

  # Simulate bundler has not yet been loaded, and keep any Bundler setting
  # from the environment the suite was started in out of every example.
  ENV.replace(ENV.to_hash.delete_if {|k, _v| k.start_with?(Bundler::EnvironmentPreserver::BUNDLER_PREFIX, "BUNDLE_") })

  ENV["BUNDLER_SPEC_RUN"] = "true"
  ENV["RUBYGEMS_GEMDEPS"] = nil
  ENV["XDG_CONFIG_HOME"] = nil
  ENV["XDG_CACHE_HOME"] = nil
  ENV["GEMRC"] = nil
  # Left set, this points the suite at the real OS credential store, where
  # specs that configure a host credential would write into the developer's
  # own keychain.
  ENV["RUBYGEMS_CREDENTIAL_STORE"] = nil

  # Prevent tests from modifying the user's global git config.
  # GIT_CONFIG_GLOBAL and GIT_CONFIG_NOSYSTEM are available since Git 2.32.
  git_version = `git --version`[/(\d+\.\d+\.\d+)/, 1]
  if Gem::Version.new(git_version) >= Gem::Version.new("2.32")
    ENV["GIT_CONFIG_GLOBAL"] = File.join(ENV["HOME"], ".gitconfig")
    ENV["GIT_CONFIG_NOSYSTEM"] = "1"
  end

  # Prevent git commands spawned by specs (directly or through Bundler)
  # from discovering the rubygems checkout itself when run in a directory
  # that is not a fixture repository, e.g. a fixture whose .git has been
  # deleted by a concurrent cleanup. Without this, repository discovery
  # walks up into the checkout and a stray `git config` writes the fixture
  # identity to the checkout's own (possibly worktree-shared) .git/config.
  ENV["GIT_CEILING_DIRECTORIES"] = [Spec::Path.tmp_root.to_s, Spec::Path.source_root.to_s].uniq.join(File::PATH_SEPARATOR)

  # Disable git background maintenance. Since Git 2.46, commands like
  # `git commit` spawn a detached `git maintenance run --auto` process,
  # which briefly creates `.git/objects/maintenance.lock`. That races with
  # specs copying repositories with FileUtils.cp_r, causing flaky ENOENT
  # failures. GIT_CONFIG_COUNT is available since Git 2.31 and silently
  # ignored by older versions.
  ENV["GIT_CONFIG_COUNT"] = "1"
  ENV["GIT_CONFIG_KEY_0"] = "maintenance.auto"
  ENV["GIT_CONFIG_VALUE_0"] = "false"

  # Don't wrap output in tests
  ENV["THOR_COLUMNS"] = "10000"

  Spec::ExampleGroup.new.instance_eval do
    build_repo1

    reset!
  end
end
