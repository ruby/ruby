# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Definition, "#to_lock" do
  let(:index) do
    build_index do
      gem "myrack", %w[0.9.1 1.0.0]
      gem "myrack-obama", "1.0" do
        dep "myrack", ">= 0"
      end
      gem "thin", "1.0" do
        dep "myrack", ">= 0"
      end

      gem "rails", "2.3.2" do
        dep "rake", "13.1.0"
        dep "actionpack", "2.3.2"
        dep "activerecord", "2.3.2"
        dep "actionmailer", "2.3.2"
        dep "activeresource", "2.3.2"
      end
      %w[actionpack activerecord actionmailer activeresource].each do |name|
        gem name, "2.3.2" do
          dep "activesupport", "2.3.2"
        end
      end
      gem "activesupport", %w[1.2.3 2.3.2 2.3.5]
      gem "rake", "13.1.0"
    end
  end

  it "adds the BUNDLED WITH section if not present" do
    locked = lock_definition(<<~G, index, lockfile: <<~L)
      source "https://gem.repo2"

      gem "myrack", "> 0"
    G
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack
    L

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack (> 0)

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "generates a simple lockfile for a single source, gem with dependencies" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "myrack-obama"
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "myrack", "1.0.0"
      c.checksum index, "myrack-obama", "1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)
          myrack-obama (1.0)
            myrack

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack-obama
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "generates a simple lockfile for a single source, gem with a version requirement" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "myrack-obama", ">= 1.0"
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "myrack", "1.0.0"
      c.checksum index, "myrack-obama", "1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)
          myrack-obama (1.0)
            myrack

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack-obama (>= 1.0)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "serializes pinned path sources to the lockfile" do
    build_lib "foo"

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "foo", "1.0"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo1"
      gem "foo", :path => "#{lib_path("foo-1.0")}"
    G

    expect(locked).to eq(<<~L)
      PATH
        remote: #{lib_path("foo-1.0")}
        specs:
          foo (1.0)

      GEM
        remote: https://gem.repo1/
        specs:

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "removes redundant sources" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "myrack", :source => "https://gem.repo2/"
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "myrack", "1.0.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "lists gems alphabetically" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "thin"
      gem "actionpack"
      gem "myrack-obama"
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "actionpack", "2.3.2"
      c.checksum index, "activesupport", "2.3.2"
      c.checksum index, "myrack", "1.0.0"
      c.checksum index, "myrack-obama", "1.0"
      c.checksum index, "thin", "1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          actionpack (2.3.2)
            activesupport (= 2.3.2)
          activesupport (2.3.2)
          myrack (1.0.0)
          myrack-obama (1.0)
            myrack
          thin (1.0)
            myrack

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        actionpack
        myrack-obama
        thin
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "orders dependencies' dependencies in alphabetical order" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "rails"
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "actionmailer", "2.3.2"
      c.checksum index, "actionpack", "2.3.2"
      c.checksum index, "activerecord", "2.3.2"
      c.checksum index, "activeresource", "2.3.2"
      c.checksum index, "activesupport", "2.3.2"
      c.checksum index, "rails", "2.3.2"
      c.checksum index, "rake", "13.1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          actionmailer (2.3.2)
            activesupport (= 2.3.2)
          actionpack (2.3.2)
            activesupport (= 2.3.2)
          activerecord (2.3.2)
            activesupport (= 2.3.2)
          activeresource (2.3.2)
            activesupport (= 2.3.2)
          activesupport (2.3.2)
          rails (2.3.2)
            actionmailer (= 2.3.2)
            actionpack (= 2.3.2)
            activerecord (= 2.3.2)
            activeresource (= 2.3.2)
            rake (= 13.1.0)
          rake (13.1.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        rails
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "orders dependencies by version" do
    # Capistrano did this (at least until version 2.5.10)
    # RubyGems 2.2 doesn't allow the specifying of a dependency twice
    # See https://github.com/ruby/rubygems/commit/03dbac93a3396a80db258d9bc63500333c25bd2f
    index = build_index do
      gem "double_deps", "1.0" do
        dep "net-ssh", ">= 1.0.0"
        dep "net-ssh", ">= 0"
      end
      gem "net-ssh", "1.0"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      gem 'double_deps'
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "double_deps", "1.0"
      c.checksum index, "net-ssh", "1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          double_deps (1.0)
            net-ssh
            net-ssh (>= 1.0.0)
          net-ssh (1.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        double_deps
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not add the :require option to the lockfile" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "myrack-obama", ">= 1.0", :require => "myrack/obama"
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "myrack", "1.0.0"
      c.checksum index, "myrack-obama", "1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)
          myrack-obama (1.0)
            myrack

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack-obama (>= 1.0)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not add the :group option to the lockfile" do
    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"

      gem "myrack-obama", ">= 1.0", :group => :test
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "myrack", "1.0.0"
      c.checksum index, "myrack-obama", "1.0"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)
          myrack-obama (1.0)
            myrack

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack-obama (>= 1.0)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "stores relative paths when the path is provided in a relative fashion and in Gemfile dir" do
    build_lib "foo", path: bundled_app("foo")

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "foo", "1.0"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo1"
      path "foo" do
        gem "foo"
      end
    G

    expect(locked).to eq(<<~L)
      PATH
        remote: foo
        specs:
          foo (1.0)

      GEM
        remote: https://gem.repo1/
        specs:

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "stores relative paths when the path is provided in a relative fashion and is above Gemfile dir" do
    build_lib "foo", path: bundled_app(File.join("..", "foo"))

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "foo", "1.0"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo1"
      path "../foo" do
        gem "foo"
      end
    G

    expect(locked).to eq(<<~L)
      PATH
        remote: ../foo
        specs:
          foo (1.0)

      GEM
        remote: https://gem.repo1/
        specs:

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "stores relative paths when the path is provided in an absolute fashion but is relative" do
    build_lib "foo", path: bundled_app("foo")

    locked = lock_definition(<<~G, index)
      source "https://gem.repo1"
      path File.expand_path("foo", __dir__) do
        gem "foo"
      end
    G

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "foo", "1.0"
    end

    expect(locked).to eq(<<~L)
      PATH
        remote: foo
        specs:
          foo (1.0)

      GEM
        remote: https://gem.repo1/
        specs:

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "stores relative paths when the path is provided for gemspec" do
    build_lib("foo", path: tmp("foo"))

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "foo", "1.0"
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo1"
      gemspec :path => "../foo"
    G

    expect(locked).to eq(<<~L)
      PATH
        remote: ../foo
        specs:
          foo (1.0)

      GEM
        remote: https://gem.repo1/
        specs:

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "keeps existing platforms in the lockfile" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "myrack", "1.0.0"
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L)
      source "https://gem.repo2/"

      gem "myrack"
    G
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        java

      DEPENDENCIES
        myrack
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    checksums.checksum(index, "myrack", "1.0.0")

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms("java", local_platform, defaults: [])}

      DEPENDENCIES
        myrack
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "adds compatible platform specific variants to the lockfile, even if resolution fallback to ruby due to some other incompatible platform specific variant" do
    simulate_platform "arm64-darwin-23" do
      index = build_index do
        gem "google-protobuf", "3.25.1"
        gem "google-protobuf", "3.25.1", "arm64-darwin-23"
        gem "google-protobuf", "3.25.1", "x64-mingw-ucrt" do
          self.required_ruby_version = "> #{Gem.ruby_version}"
        end
      end

      locked = lock_definition(<<~G, index) {|definition| definition.add_platform(Gem::Platform.new("x64-mingw-ucrt")) }
        source "https://gem.repo4"
        gem "google-protobuf"
      G

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "google-protobuf", "3.25.1"
        c.checksum index, "google-protobuf", "3.25.1", "arm64-darwin-23"
      end

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            google-protobuf (3.25.1)
            google-protobuf (3.25.1-arm64-darwin-23)

        PLATFORMS
          arm64-darwin-23
          ruby
          x64-mingw-ucrt

        DEPENDENCIES
          google-protobuf
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "persists the spec's specific platform to the lockfile" do
    index = build_index do
      gem "platform_specific", "1.0", Gem::Platform.new("universal-java-16")
    end

    simulate_platform "universal-java-16" do
      locked = lock_definition(<<~G, index)
        source "https://gem.repo2"
        gem "platform_specific"
      G

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "platform_specific", "1.0", "universal-java-16"
      end

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo2/
          specs:
            platform_specific (1.0-universal-java-16)

        PLATFORMS
          universal-java-16

        DEPENDENCIES
          platform_specific
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "does not add duplicate gems" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "activesupport", "2.3.5")
      c.checksum(index, "myrack", "1.0.0")
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"
      gem "myrack"
    G

    locked = lock_definition(<<~G, index, lockfile: locked)
      source "https://gem.repo2/"
      gem "myrack"
      gem "activesupport"
    G

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          activesupport (2.3.5)
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        activesupport
        myrack
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not add duplicate dependencies" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "myrack", "1.0.0")
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"
      gem "myrack"
      gem "myrack"
    G

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not add duplicate dependencies with versions" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "myrack", "1.0.0")
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"
      gem "myrack", "1.0"
      gem "myrack", "1.0"
    G

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack (= 1.0)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not add duplicate dependencies in different groups" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "myrack", "1.0.0")
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"
      gem "myrack", "1.0", :group => :one
      gem "myrack", "1.0", :group => :two
    G

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (1.0.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack (= 1.0)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "works correctly with multiple version dependencies" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "myrack", "0.9.1")
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"
      gem "myrack", "> 0.9", "< 1.0"
    G

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (0.9.1)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack (> 0.9, < 1.0)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "captures the Ruby version in the lockfile" do
    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum(index, "myrack", "0.9.1")
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2/"
      ruby '#{Gem.ruby_version}'
      gem "myrack", "> 0.9", "< 1.0"
    G

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo2/
        specs:
          myrack (0.9.1)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack (> 0.9, < 1.0)
      #{checksums}
      RUBY VERSION
        #{Bundler::RubyVersion.system}

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically fixes the lockfile when it's missing deps, they conflict with other locked deps, but conflicts are fixable" do
    index = build_index do
      gem "other_dep", "0.9"
      gem "other_dep", "1.0"
      gem "myrack", "0.9.1"
      gem "myrack_middleware", "1.0" do
        dep "myrack", "= 0.9.1"
        dep "other_dep", "= 0.9"
      end
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, materialize: true)
      source "https://gem.repo4"
      gem "myrack_middleware"
      gem "other_dep"
    G
      GEM
        remote: https://gem.repo4/
        specs:
          myrack_middleware (1.0)
          other_dep (1.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack_middleware
        other_dep

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          myrack (0.9.1)
          myrack_middleware (1.0)
            myrack (= 0.9.1)
            other_dep (= 0.9)
          other_dep (0.9)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack_middleware
        other_dep

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically fixes the lockfile when it's missing multiple deps, they conflict with other locked deps, but conflicts are fixable" do
    index = build_index do
      gem "other_dep", "0.9"
      gem "other_dep", "1.0"
      gem "myrack", "0.9.1"
      gem "myrack_middleware", "1.0" do
        dep "myrack", "= 0.9.1"
      end
      gem "another_dep_middleware", "1.0" do
        dep "other_dep", "= 0.9"
      end
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, materialize: true)
      source "https://gem.repo4"
      gem "myrack_middleware"
      gem "another_dep_middleware"
    G
      GEM
        remote: https://gem.repo4/
        specs:
          myrack_middleware (1.0)
          another_dep_middleware (1.0)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        myrack_middleware
        another_dep_middleware

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          another_dep_middleware (1.0)
            other_dep (= 0.9)
          myrack (0.9.1)
          myrack_middleware (1.0)
            myrack (= 0.9.1)
          other_dep (0.9)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        another_dep_middleware
        myrack_middleware

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end
end
