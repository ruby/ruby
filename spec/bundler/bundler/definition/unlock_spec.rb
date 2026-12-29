# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Definition, "#to_lock with unlocked gems" do
  it "updates specific gems using --update, even if that requires unlocking other top level gems" do
    index = build_index do
      gem "prism", "0.15.1"
      gem "prism", "0.24.0"
      gem "ruby-lsp", "0.12.0" do
        dep "prism", "< 0.24.0"
      end
      gem "ruby-lsp", "0.16.1" do
        dep "prism", ">= 0.24.0"
      end
      gem "tapioca", "0.11.10" do
        dep "prism", "< 0.24.0"
      end
      gem "tapioca", "0.13.1" do
        dep "prism", ">= 0.24.0"
      end
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: { gems: ["tapioca"] })
      source "https://gem.repo4"

      gem "tapioca"
      gem "ruby-lsp"
    G
      GEM
        remote: https://gem.repo4
        specs:
          prism (0.15.1)
          ruby-lsp (0.12.0)
            prism (< 0.24.0)
          tapioca (0.11.10)
            prism (< 0.24.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        ruby-lsp
        tapioca

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to include("tapioca (0.13.1)")
  end

  it "updates specific gems using --update, even if that requires unlocking other top level gems, but only as few as possible" do
    index = build_index do
      gem "prism", "0.15.1"
      gem "prism", "0.24.0"
      gem "ruby-lsp", "0.12.0" do
        dep "prism", "< 0.24.0"
      end
      gem "ruby-lsp", "0.16.1" do
        dep "prism", ">= 0.24.0"
      end
      gem "tapioca", "0.11.10" do
        dep "prism", "< 0.24.0"
      end
      gem "tapioca", "0.13.1" do
        dep "prism", ">= 0.24.0"
      end
      gem "other-prism-dependent", "1.0.0" do
        dep "prism", ">= 0.15.1"
      end
      gem "other-prism-dependent", "1.1.0" do
        dep "prism", ">= 0.15.1"
      end
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: { gems: ["tapioca"] })
      source "https://gem.repo4"

      gem "tapioca"
      gem "ruby-lsp"
      gem "other-prism-dependent"
    G
      GEM
        remote: https://gem.repo4
        specs:
          other-prism-dependent (1.0.0)
            prism (>= 0.15.1)
          prism (0.15.1)
          ruby-lsp (0.12.0)
            prism (< 0.24.0)
          tapioca (0.11.10)
            prism (< 0.24.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        ruby-lsp
        tapioca

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to include("tapioca (0.13.1)")
    expect(locked).to include("other-prism-dependent (1.0.0)")
  end

  it "does not accidentally resolves to prereleases" do
    index = build_index do
      gem "autoproj", "2.0.3" do
        dep "autobuild", ">= 1.10.0.a"
        dep "tty-prompt", ">= 0"
      end
      gem "tty-prompt", "0.6.0"
      gem "tty-prompt", "0.7.0"
      gem "autobuild", "1.10.0.b3"
      gem "autobuild", "1.10.1" do
        dep "tty-prompt", "~> 0.6.0"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo4"
      gem "autoproj", ">= 2.0.0"
    G

    expect(locked).not_to include("autobuild (1.10.0.b3)")
    expect(locked).to include("autobuild (1.10.1)")
  end

  # Newer rails depends on Bundler, while ancient Rails does not. Bundler tries
  # a first resolution pass that does not consider pre-releases. However, when
  # using a pre-release Bundler (like the .dev version), that results in that
  # pre-release being ignored and resolving to a version that does not depend on
  # Bundler at all. We should avoid that and still consider .dev Bundler.
  #
  it "does not ignore prereleases with there's only one candidate" do
    index = build_index do
      gem "rails", "7.4.0.2" do
        dep "bundler", ">= 1.15.0"
      end
      gem "rails", "2.3.18"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo4"
      gem "rails"
    G

    expect(locked).not_to include("rails (2.3.18)")
    expect(locked).to include("rails (7.4.0.2)")
  end

  it "locks a transitive prerelease when the stable release has a conflicting dependency" do
    index = build_index do
      gem "aa", "1.0.0" do
        dep "bb", "~> 1.0.0.rc1"
        dep "cc", "~> 1.0"
      end
      gem "bb", "1.0.0.rc1"
      gem "bb", "1.0.0" do
        dep "cc", ">= 2.0"
      end
      gem "cc", "1.0.0"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo4"
      gem "aa"
    G

    expect(locked).to include("aa (1.0.0)", "bb (1.0.0.rc1)", "cc (1.0.0)")
  end

  it "does not downgrade top level dependencies" do
    index = build_index do
      gem "govuk_app_config", "0.1.0"
      gem "govuk_app_config", "4.13.0" do
        dep "railties", ">= 5.0"
      end
      %w[7.0.4.1 7.0.4.3].each do |v|
        gem "railties", v do
          dep "actionpack", v
          dep "activesupport", v
        end

        gem "activesupport", v
        gem "actionpack", v
      end
    end

    # Simulate out of sync lockfile because top level dependency on
    # activesuport has just been added to the Gemfile, and locked to a higher
    # version
    locked = simulate_platform "arm64-darwin-22" do
      lock_definition(<<~G, index, lockfile: <<~L)
        source "https://gem.repo4"

        gem "govuk_app_config"
        gem "activesupport", "7.0.4.3"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            actionpack (7.0.4.1)
            activesupport (7.0.4.1)
            govuk_app_config (4.13.0)
              railties (>= 5.0)
            railties (7.0.4.1)
              actionpack (= 7.0.4.1)
              activesupport (= 7.0.4.1)

        PLATFORMS
          arm64-darwin-22

        DEPENDENCIES
          govuk_app_config

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          actionpack (7.0.4.3)
          activesupport (7.0.4.3)
          govuk_app_config (4.13.0)
            railties (>= 5.0)
          railties (7.0.4.3)
            actionpack (= 7.0.4.3)
            activesupport (= 7.0.4.3)

      PLATFORMS
        arm64-darwin-22

      DEPENDENCIES
        activesupport (= 7.0.4.3)
        govuk_app_config

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not go to an older version, even if the version upgrade that could cause another gem to downgrade is activated first" do
    index = build_index do
      # countries is processed before country_select by the resolver due to having less spec groups (groups of versions with the same dependencies) (2 vs 3)
      gem "countries", "2.1.4"
      gem "countries", "3.1.0"
      gem "countries", "4.0.0" do
        dep "sixarm_ruby_unaccent", "~> 1.1"
      end
      gem "country_select", "1.2.0"
      gem "country_select", "2.1.4" do
        dep "countries", "~> 2.0"
      end
      gem "country_select", "3.1.1" do
        dep "countries", "~> 2.0"
      end
      gem "country_select", "5.1.0" do
        dep "countries", "~> 3.0"
      end
      gem "sixarm_ruby_unaccent", "1.1.0"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "countries", "3.1.0")
      c.checksum(index, "country_select", "5.1.0")
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          countries (3.1.0)
          country_select (5.1.0)
            countries (~> 3.0)

      PLATFORMS
        #{local_platform}

      DEPENDENCIES
        countries
        country_select
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    locked = lock_definition(<<~G, index, lockfile: original_lockfile, unlock: true)
      source "https://gem.repo4"

      gem "country_select"
      gem "countries"
    G

    expect(locked).to eq(original_lockfile)
  end

  it "downgrades indirect dependencies if required to fulfill an explicit upgrade request" do
    index = build_index do
      gem "rbs", "3.6.1"
      gem "rbs", "3.9.4"
      gem "solargraph", "0.56.0" do
        dep "rbs", "~> 3.3"
      end
      gem "solargraph", "0.56.2" do
        dep "rbs", "~> 3.6.1"
      end
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: { gems: ["solargraph"] })
      source "https://gem.repo4"

      gem 'solargraph', '~> 0.56.0'
    G
      GEM
        remote: https://gem.repo4/
        specs:
          rbs (3.9.4)
          solargraph (0.56.0)
            rbs (~> 3.3)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        solargraph (~> 0.56.0)

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to include("solargraph (0.56.2)")
  end

  it "does not downgrade direct dependencies unnecessarily" do
    index = build_index do
      gem "redis", "4.8.1"
      gem "redis", "5.3.0"
      gem "sidekiq", "6.5.5" do
        dep "redis", ">= 4.5.0"
      end
      gem "sidekiq", "6.5.12" do
        dep "redis", [">= 4.5.0", "< 5"]
      end
      # one version of sidekiq above Gemfile's range is needed to make the
      # resolver choose `redis` first and trying to upgrade it, reproducing
      # the accidental sidekiq downgrade as a result
      gem "sidekiq", "7.0.0 " do
        dep "redis", ">= 4.2.0"
      end
      gem "sentry-sidekiq", "5.22.0" do
        dep "sidekiq", ">= 3.0"
      end
      gem "sentry-sidekiq", "5.22.4" do
        dep "sidekiq", ">= 3.0"
      end
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          redis (4.8.1)
          sentry-sidekiq (5.22.0)
            sidekiq (>= 3.0)
          sidekiq (6.5.12)
            redis (>= 4.5.0, < 5)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        redis
        sentry-sidekiq
        sidekiq (~> 6.5)

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    locked = lock_definition(<<~G, index, lockfile: original_lockfile, unlock: { gems: ["sentry-sidekiq"] })
      source "https://gem.repo4"

      gem "redis"
      gem "sidekiq", "~> 6.5"
      gem "sentry-sidekiq"
    G

    expect(locked).to eq(original_lockfile.sub("sentry-sidekiq (5.22.0)", "sentry-sidekiq (5.22.4)"))
  end

  it "automatically updates lockfile to use the older version" do
    current_minor = current_ruby_minor
    next_minor = next_ruby_minor

    index = build_index do
      gem "parallel_tests", "3.7.0" do
        self.required_ruby_version = ">= #{current_minor}"
      end
      gem "parallel_tests", "3.8.0" do
        self.required_ruby_version = ">= #{next_minor}"
      end
    end

    checksums = checksums_section do |c|
      c.checksum index, "parallel_tests", "3.8.0"
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, materialize: true)
      source "https://gem.repo2"
      gem 'parallel_tests'
    G
      GEM
        remote: https://gem.repo2/
        specs:
          parallel_tests (3.8.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        parallel_tests
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "parallel_tests", "3.7.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          parallel_tests (3.7.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        parallel_tests
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically updates lockfile to use the older compatible versions" do
    current_minor = current_ruby_minor
    next_minor = next_ruby_minor

    index = build_index do
      gem "rubocop", "1.28.2" do
        self.required_ruby_version = ">= #{current_minor}"
        dep "rubocop-ast", [">= 1.17.0", "< 2.0"]
      end
      gem "rubocop", "1.35.0" do
        self.required_ruby_version = ">= #{next_minor}"
        dep "rubocop-ast", [">= 1.20.1", "< 2.0"]
      end
      gem "rubocop-ast", "1.17.0" do
        self.required_ruby_version = ">= #{current_minor}"
      end
      gem "rubocop-ast", "1.21.0" do
        self.required_ruby_version = ">= #{next_minor}"
      end
    end

    checksums = checksums_section do |c|
      c.checksum index, "rubocop", "1.35.0"
      c.checksum index, "rubocop-ast", "1.21.0"
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, materialize: true)
      source "https://gem.repo2"
      gem 'rubocop'
    G
      GEM
        remote: https://gem.repo2/
        specs:
          rubocop (1.35.0)
            rubocop-ast (>= 1.20.1, < 2.0)
          rubocop-ast (1.21.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        rubocop
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "rubocop", "1.28.2"
      c.checksum index, "rubocop-ast", "1.17.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          rubocop (1.28.2)
            rubocop-ast (>= 1.17.0, < 2.0)
          rubocop-ast (1.17.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        rubocop
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end
end
