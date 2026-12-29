# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Definition, "#to_lock with platforms" do
  it "supports adding new platforms, when most specific locked platform is not the current platform, and current resolve is not compatible with the target platform" do
    simulate_platform "arm64-darwin-23" do
      index = build_index do
        gem "foo", "1.0", "arm64-darwin"
        gem "foo", "1.0", "java"
      end

      locked = lock_definition(<<~G, index, lockfile: <<~L) {|definition| definition.add_platform(Gem::Platform.new("java")) }
        source "https://gem.repo4"

        gem "foo"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            foo (1.0-arm64-darwin)

        PLATFORMS
          arm64-darwin

        DEPENDENCIES
          foo

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            foo (1.0-arm64-darwin)
            foo (1.0-java)

        PLATFORMS
          arm64-darwin
          java

        DEPENDENCIES
          foo

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "also cleans up redundant platform gems when removing platforms" do
    index = build_index do
      gem "nokogiri", "1.12.0"
      gem "nokogiri", "1.12.0", "x86_64-darwin"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "nokogiri", "1.12.0"
      c.checksum index, "nokogiri", "1.12.0", "x86_64-darwin"
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          nokogiri (1.12.0)
          nokogiri (1.12.0-x86_64-darwin)

      PLATFORMS
        ruby
        x86_64-darwin

      DEPENDENCIES
        nokogiri
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    checksums.delete("nokogiri", Gem::Platform::RUBY)

    locked = simulate_platform "x86_64-darwin-22" do
      lock_definition(<<~G, index, lockfile: original_lockfile) {|definition| definition.remove_platform(Gem::Platform.new("ruby")) }
        source "https://gem.repo4"

        gem "nokogiri"
      G
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          nokogiri (1.12.0-x86_64-darwin)

      PLATFORMS
        x86_64-darwin

      DEPENDENCIES
        nokogiri
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  # from https://github.com/rubygems/bundler/issues/4896
  it "properly adds platforms when platform requirements come from different dependencies" do
    index = build_index do
      gem "ffi", "1.9.14"
      gem "ffi", "1.9.14", "x86-mingw32"
      gem "gssapi", "0.1"
      gem "gssapi", "0.2"
      gem "gssapi", "0.3"
      gem "gssapi", "1.2.0" do
        dep "ffi", ">= 1.0.1"
      end
      gem "mixlib-shellout", "2.2.6"
      gem "mixlib-shellout", "2.2.6", "universal-mingw32" do
        dep "win32-process", "~> 0.8.2"
      end

      # we need all these versions to get the sorting the same as it would be
      # pulling from rubygems.org
      gem "win32-process", %w[0.8.3 0.8.2 0.8.1 0.8.0] do
        dep "ffi", ">= 1.0.0"
      end
    end

    locked = simulate_platform "x86-mingw32" do
      lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "mixlib-shellout"
        gem "gssapi"
      G
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "ffi", "1.9.14"
      c.checksum index, "ffi", "1.9.14", "x86-mingw32"
      c.checksum index, "gssapi", "1.2.0"
      c.checksum index, "mixlib-shellout", "2.2.6"
      c.checksum index, "mixlib-shellout", "2.2.6", "universal-mingw32"
      c.checksum index, "win32-process", "0.8.3"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          ffi (1.9.14)
          ffi (1.9.14-x86-mingw32)
          gssapi (1.2.0)
            ffi (>= 1.0.1)
          mixlib-shellout (2.2.6)
          mixlib-shellout (2.2.6-universal-mingw32)
            win32-process (~> 0.8.2)
          win32-process (0.8.3)
            ffi (>= 1.0.0)

      PLATFORMS
        x86-mingw32

      DEPENDENCIES
        gssapi
        mixlib-shellout
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    bundle_config "force_ruby_platform true"

    locked = lock_definition(<<~G, index, lockfile: locked)
      source "https://gem.repo4"

      gem "mixlib-shellout"
      gem "gssapi"
    G

    checksums.checksum index, "ffi", "1.9.14"
    checksums.checksum index, "mixlib-shellout", "2.2.6"

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          ffi (1.9.14)
          ffi (1.9.14-x86-mingw32)
          gssapi (1.2.0)
            ffi (>= 1.0.1)
          mixlib-shellout (2.2.6)
          mixlib-shellout (2.2.6-universal-mingw32)
            win32-process (~> 0.8.2)
          win32-process (0.8.3)
            ffi (>= 1.0.0)

      PLATFORMS
        ruby
        x86-mingw32

      DEPENDENCIES
        gssapi
        mixlib-shellout
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "adds all more specific candidates when they all have the same dependencies" do
    index = build_index do
      gem "libv8", "8.4.255.0", "x86_64-darwin-19"
      gem "libv8", "8.4.255.0", "x86_64-darwin-20"
    end

    locked = simulate_platform "x86_64-darwin-19" do
      lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "libv8"
      G
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "libv8", "8.4.255.0", "x86_64-darwin-19"
      c.checksum index, "libv8", "8.4.255.0", "x86_64-darwin-20"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          libv8 (8.4.255.0-x86_64-darwin-19)
          libv8 (8.4.255.0-x86_64-darwin-20)

      PLATFORMS
        x86_64-darwin-19
        x86_64-darwin-20

      DEPENDENCIES
        libv8
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not conflict on ruby requirements when adding new platforms" do
    next_minor = next_ruby_minor

    index = build_index do
      gem "raygun-apm", "1.0.78", "x86_64-linux" do
        self.required_ruby_version = "< #{next_minor}.dev"
      end
      gem "raygun-apm", "1.0.78", "universal-darwin" do
        self.required_ruby_version = "< #{next_minor}.dev"
      end
      gem "raygun-apm", "1.0.78", "x64-mingw-ucrt" do
        self.required_ruby_version = "< #{next_minor}.dev"
      end
      gem "raygun-apm", "1.0.78", "x64-mswin64" do
        self.required_ruby_version = "< #{next_minor}.dev"
      end
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L) {|definition| definition.add_platform(Gem::Platform.new("x86_64-linux")) }
      source "https://gem.repo4"

      gem "raygun-apm"
    G
      GEM
        remote: https://gem.repo4/
        specs:
          raygun-apm (1.0.78-universal-darwin)

      PLATFORMS
        x86_64-darwin-19

      DEPENDENCIES
        raygun-apm

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to include("raygun-apm (1.0.78-x86_64-linux)")
  end

  it "adds platform specific gems as necessary, even when adding the current platform" do
    index = build_index do
      gem "nokogiri", "1.16.0"
      gem "nokogiri", "1.16.0", "x86_64-linux"
    end

    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index, lockfile: <<~L) {|definition| definition.add_platform(Gem::Platform.new("x86_64-linux")) }
        source "https://gem.repo4"

        gem "nokogiri"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.16.0)

        PLATFORMS
          ruby

        DEPENDENCIES
          nokogiri

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          nokogiri (1.16.0)
          nokogiri (1.16.0-x86_64-linux)

      PLATFORMS
        ruby
        x86_64-linux

      DEPENDENCIES
        nokogiri

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not end up including gems scoped to other platforms in the lockfile" do
    index = build_index do
      gem "tzinfo-data", "1.2022.7"
      gem "rails", "7.1.0.alpha" do
        dep "activesupport", ">= 0"
      end
      gem "activesupport", "7.1.0.alpha"
    end

    locked = simulate_platform "x86_64-darwin-22" do
      lock_definition(<<~G, index)
        source "https://gem.repo4"
        gem "rails"
        gem "tzinfo-data", platform: :windows
      G
    end

    expect(locked).not_to include("tzinfo-data (1.2022.7)")
  end

  it "does not remove any gems" do
    index = build_index do
      gem "ffi", "1.1.0", "x86_64-linux"
      gem "ffi", "1.1.0", "arm64-darwin"
    end

    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index, lockfile: <<~L, unlock: true)
        source "https://gem.repo4"

        gem "ffi"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            ffi (1.1.0-arm64-darwin)

        PLATFORMS
           arm64-darwin

        DEPENDENCIES
          ffi

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          ffi (1.1.0-arm64-darwin)
          ffi (1.1.0-x86_64-linux)

      PLATFORMS
        arm64-darwin
        x86_64-linux

      DEPENDENCIES
        ffi

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  describe "after normalizing the platforms on linux" do
    let(:index) do
      build_index do
        gem "irb", "1.0.0"
        gem "irb", "1.0.0", "x86_64-linux"
      end
    end

    let(:normalized_lockfile) do
      <<~L
        GEM
          remote: https://gem.repo4/
          specs:
            irb (1.0.0)
            irb (1.0.0-x86_64-linux)

        PLATFORMS
          ruby
          x86_64-linux

        DEPENDENCIES
          irb

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end

    def normalize_platforms(lockfile)
      simulate_platform "x86_64-linux" do
        lock_definition(<<~G, index, lockfile: lockfile, &:normalize_platforms)
          source "https://gem.repo4"

          gem "irb"
        G
      end
    end

    it "is a noop when already normalized" do
      expect(normalize_platforms(normalized_lockfile)).to eq(normalized_lockfile)
    end

    it "normalizes the list of platforms and native gems in the lockfile" do
      locked = normalize_platforms(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            irb (1.0.0)

        PLATFORMS
           ruby

        DEPENDENCIES
          irb

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(normalized_lockfile)
    end
  end

  describe "after normalizing the platforms on darwin" do
    let(:index) do
      build_index do
        gem "irb", "1.0.0"
        gem "irb", "1.0.0", "arm64-darwin"
      end
    end

    let(:normalized_lockfile) do
      <<~L
        GEM
          remote: https://gem.repo4/
          specs:
            irb (1.0.0)
            irb (1.0.0-arm64-darwin)

        PLATFORMS
          arm64-darwin
          ruby

        DEPENDENCIES
          irb

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end

    def normalize_platforms(lockfile)
      simulate_platform "arm64-darwin-23" do
        lock_definition(<<~G, index, lockfile: lockfile, &:normalize_platforms)
          source "https://gem.repo4"

          gem "irb"
        G
      end
    end

    it "is a noop when already normalized" do
      expect(normalize_platforms(normalized_lockfile)).to eq(normalized_lockfile)
    end

    it "normalizes the list of platforms and native gems when having only ruby" do
      locked = normalize_platforms(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            irb (1.0.0)

        PLATFORMS
           ruby

        DEPENDENCIES
          irb

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(normalized_lockfile)
    end

    ["arm64-darwin-23", "arm64-darwin-22"].each do |locked_platform|
      it "removes the version of a locked #{locked_platform} platform" do
        locked = normalize_platforms(<<~L)
          GEM
            remote: https://gem.repo4/
            specs:
              irb (1.0.0-arm64-darwin)

          PLATFORMS
             #{locked_platform}

          DEPENDENCIES
            irb

          BUNDLED WITH
            #{Bundler::VERSION}
        L

        expect(locked).to eq(normalized_lockfile)
      end
    end
  end

  it "removes invalid platforms when normalizing the platforms" do
    index = build_index do
      gem "sorbet-static", "1.0", "x86_64-linux"
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          sorbet-static (1.0-x86_64-linux)

      PLATFORMS
        ruby
        x86_64-linux

      DEPENDENCIES
        sorbet-static

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index, lockfile: original_lockfile, &:normalize_platforms)
        source "https://gem.repo4"

        gem "sorbet-static"
      G
    end

    expect(locked).to eq(original_lockfile.gsub(/^  ruby\n/m, ""))
  end

  it "automatically fixes the lockfile if ruby platform is locked and some gem has no ruby variant available" do
    index = build_index do
      gem "sorbet-static-and-runtime", "0.5.10160" do
        dep "sorbet", "= 0.5.10160"
        dep "sorbet-runtime", "= 0.5.10160"
      end
      gem "sorbet", "0.5.10160" do
        dep "sorbet-static", "= 0.5.10160"
      end
      gem "sorbet-runtime", "0.5.10160"
      gem "sorbet-static", "0.5.10160", Gem::Platform.local
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: true, materialize: true)
      source "https://gem.repo4"

      gem "sorbet-static-and-runtime"
    G
      GEM
        remote: https://gem.repo4/
        specs:
          sorbet (0.5.10160)
            sorbet-static (= 0.5.10160)
          sorbet-runtime (0.5.10160)
          sorbet-static (0.5.10160-#{Gem::Platform.local})
          sorbet-static-and-runtime (0.5.10160)
            sorbet (= 0.5.10160)
            sorbet-runtime (= 0.5.10160)

      PLATFORMS
        #{lockfile_platforms}

      DEPENDENCIES
        sorbet-static-and-runtime

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          sorbet (0.5.10160)
            sorbet-static (= 0.5.10160)
          sorbet-runtime (0.5.10160)
          sorbet-static (0.5.10160-#{Gem::Platform.local})
          sorbet-static-and-runtime (0.5.10160)
            sorbet (= 0.5.10160)
            sorbet-runtime (= 0.5.10160)

      PLATFORMS
        #{local_platform}

      DEPENDENCIES
        sorbet-static-and-runtime

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically fixes the lockfile if both ruby platform and a more specific platform are locked, and some gem has no ruby variant available" do
    index = build_index do
      gem "nokogiri", "1.12.0"
      gem "nokogiri", "1.12.0", "x86_64-darwin"
      gem "nokogiri", "1.13.0"
      gem "nokogiri", "1.13.0", "x86_64-darwin"
      gem "sorbet-static", "0.5.10601", "x86_64-darwin"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "nokogiri", "1.13.0", "x86_64-darwin"
      c.checksum index, "sorbet-static", "0.5.10601", "x86_64-darwin"
    end

    locked = simulate_platform "x86_64-darwin-22" do
      lock_definition(<<~G, index, lockfile: <<~L, unlock: { gems: ["nokogiri"], conservative: true }, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "sorbet-static"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.12.0)
            nokogiri (1.12.0-x86_64-darwin)
            sorbet-static (0.5.10601-x86_64-darwin)

        PLATFORMS
          ruby
          x86_64-darwin

        DEPENDENCIES
          nokogiri
          sorbet-static
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end

    checksums.checksum index, "nokogiri", "1.13.0"

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          nokogiri (1.13.0)
          nokogiri (1.13.0-x86_64-darwin)
          sorbet-static (0.5.10601-x86_64-darwin)

      PLATFORMS
        x86_64-darwin

      DEPENDENCIES
        nokogiri
        sorbet-static
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "locks ruby fallback variant dependencies without adding the ruby platform" do
    index = build_index do
      gem "native_tool", "1.0" do
        dep "rake", ">= 0"
      end
      gem "native_tool", "1.0", "x86_64-linux"
      gem "rake", "1.0"
      gem "sorbet-static", "0.5.10601", "x86_64-linux"
    end

    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "native_tool"
        gem "sorbet-static"
      G
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "native_tool", "1.0"
      c.checksum index, "native_tool", "1.0", "x86_64-linux"
      c.checksum index, "rake", "1.0"
      c.checksum index, "sorbet-static", "0.5.10601", "x86_64-linux"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          native_tool (1.0)
            rake
          native_tool (1.0-x86_64-linux)
          rake (1.0)
          sorbet-static (0.5.10601-x86_64-linux)

      PLATFORMS
        x86_64-linux

      DEPENDENCIES
        native_tool
        sorbet-static
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically fixes the lockfile if only ruby platform is locked and some gem has no ruby variant available" do
    index = build_index do
      gem "sorbet-static-and-runtime", "0.5.10160" do
        dep "sorbet", "= 0.5.10160"
        dep "sorbet-runtime", "= 0.5.10160"
      end
      gem "sorbet", "0.5.10160" do
        dep "sorbet-static", "= 0.5.10160"
      end
      gem "sorbet-runtime", "0.5.10160"
      gem "sorbet-static", "0.5.10160", Gem::Platform.local
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: true, materialize: true)
      source "https://gem.repo4"

      gem "sorbet-static-and-runtime"
    G
      GEM
        remote: https://gem.repo4/
        specs:
          sorbet (0.5.10160)
            sorbet-static (= 0.5.10160)
          sorbet-runtime (0.5.10160)
          sorbet-static (0.5.10160-#{Gem::Platform.local})
          sorbet-static-and-runtime (0.5.10160)
            sorbet (= 0.5.10160)
            sorbet-runtime (= 0.5.10160)

      PLATFORMS
        ruby

      DEPENDENCIES
        sorbet-static-and-runtime

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          sorbet (0.5.10160)
            sorbet-static (= 0.5.10160)
          sorbet-runtime (0.5.10160)
          sorbet-static (0.5.10160-#{Gem::Platform.local})
          sorbet-static-and-runtime (0.5.10160)
            sorbet (= 0.5.10160)
            sorbet-runtime (= 0.5.10160)

      PLATFORMS
        #{local_platform}

      DEPENDENCIES
        sorbet-static-and-runtime

      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically fixes the lockfile when adding a gem that introduces dependencies with no ruby platform variants transitively" do
    simulate_platform "x86_64-linux" do
      index = build_index do
        gem "nokogiri", "1.18.2"
        gem "nokogiri", "1.18.2", "x86_64-linux"
        gem "sorbet", "0.5.11835" do
          dep "sorbet-static", "= 0.5.11835"
        end
        gem "sorbet-static", "0.5.11835", "x86_64-linux"
      end

      locked = lock_definition(<<~G, index, lockfile: <<~L)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "sorbet"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.18.2)
            nokogiri (1.18.2-x86_64-linux)

        PLATFORMS
          ruby
          x86_64-linux

        DEPENDENCIES
          nokogiri

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.18.2)
            nokogiri (1.18.2-x86_64-linux)
            sorbet (0.5.11835)
              sorbet-static (= 0.5.11835)
            sorbet-static (0.5.11835-x86_64-linux)

        PLATFORMS
          x86_64-linux

        DEPENDENCIES
          nokogiri
          sorbet

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "automatically fixes the lockfile if multiple platforms locked, but no valid versions of direct dependencies for all of them" do
    simulate_platform "x86_64-linux" do
      index = build_index do
        gem "nokogiri", "1.14.0", "x86_64-linux"
        gem "nokogiri", "1.14.0", "arm-linux"
        gem "sorbet-static", "0.5.10696", "x86_64-linux"
      end

      locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: true, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "sorbet-static"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.14.0-arm-linux)
            nokogiri (1.14.0-x86_64-linux)
            sorbet-static (0.5.10696-x86_64-linux)

        PLATFORMS
          aarch64-linux
          arm-linux
          x86_64-linux

        DEPENDENCIES
          nokogiri
          sorbet-static

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.14.0-x86_64-linux)
            sorbet-static (0.5.10696-x86_64-linux)

        PLATFORMS
          x86_64-linux

        DEPENDENCIES
          nokogiri
          sorbet-static

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "automatically fixes the lockfile if locked only to ruby, and some locked specs don't meet locked dependencies" do
    simulate_platform "x86_64-linux" do
      index = build_index do
        gem "ibandit", "0.7.0" do
          dep "i18n", "~> 0.7.0"
        end
        gem "i18n", "0.7.0.beta1"
        gem "i18n", "0.7.0"
      end

      locked = lock_definition(<<~G, index, lockfile: <<~L, unlock: { gems: ["i18n"] })
        source "https://gem.repo4"

        gem "ibandit", "~> 0.7.0"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            i18n (0.7.0.beta1)
            ibandit (0.7.0)
              i18n (~> 0.7.0)

        PLATFORMS
          ruby

        DEPENDENCIES
          ibandit (~> 0.7.0)

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            i18n (0.7.0)
            ibandit (0.7.0)
              i18n (~> 0.7.0)

        PLATFORMS
          ruby

        DEPENDENCIES
          ibandit (~> 0.7.0)

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "does not remove ruby if gems for other platforms, and not present in the lockfile, exist in the Gemfile" do
    index = build_index do
      gem "nokogiri", "1.13.8"
      gem "nokogiri", "1.13.8", Gem::Platform.local
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "nokogiri", "1.13.8"
      c.checksum index, "nokogiri", "1.13.8", Gem::Platform.local
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          nokogiri (1.13.8)
          nokogiri (1.13.8-#{Gem::Platform.local})

      PLATFORMS
        #{lockfile_platforms("ruby")}

      DEPENDENCIES
        nokogiri
        tzinfo (~> 1.2)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    locked = lock_definition(<<~G, index, lockfile: original_lockfile, unlock: true)
      source "https://gem.repo4"

      gem "nokogiri"

      gem "tzinfo", "~> 1.2", platform: :#{not_local_tag}
    G

    expect(locked).to eq(original_lockfile)
  end

  it "does not remove ruby if gems for other platforms, and not present in the lockfile, exist in the Gemfile, and the lockfile only has ruby" do
    index = build_index do
      gem "nokogiri", "1.13.8"
      gem "nokogiri", "1.13.8", "arm64-darwin"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "nokogiri", "1.13.8"
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          nokogiri (1.13.8)

      PLATFORMS
        ruby

      DEPENDENCIES
        nokogiri
        tzinfo (~> 1.2)
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    locked = simulate_platform "arm64-darwin-23" do
      lock_definition(<<~G, index, lockfile: original_lockfile, unlock: true)
        source "https://gem.repo4"

        gem "nokogiri"

        gem "tzinfo", "~> 1.2", platforms: %i[windows jruby]
      G
    end

    expect(locked).to eq(original_lockfile)
  end

  it "does not remove ruby when adding a new gem to the Gemfile" do
    index = build_index do
      gem "concurrent-ruby", "1.2.2"
      gem "myrack", "3.0.7"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "concurrent-ruby", "1.2.2"
      c.checksum index, "myrack", "3.0.7"
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L)
      source "https://gem.repo4"

      gem "concurrent-ruby"
      gem "myrack"
    G
      GEM
        remote: https://gem.repo4/
        specs:
          concurrent-ruby (1.2.2)

      PLATFORMS
        ruby

      DEPENDENCIES
        concurrent-ruby
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          concurrent-ruby (1.2.2)
          myrack (3.0.7)

      PLATFORMS
        #{lockfile_platforms(generic_default_locked_platform || local_platform, defaults: ["ruby"])}

      DEPENDENCIES
        concurrent-ruby
        myrack
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "automatically adds the ruby variant to the lockfile if the specific platform is locked and we move to a newer ruby version for which a native package is not available" do
    #
    # Given an existing application using native gems (e.g., nokogiri)
    # And a lockfile generated with a stable ruby version
    # When want test the application against ruby-head and `bundle install`
    # Then bundler should fall back to the generic ruby platform gem
    #
    simulate_platform "x86_64-linux" do
      index = build_index do
        gem "nokogiri", "1.14.0"
        gem "nokogiri", "1.14.0", "x86_64-linux" do
          self.required_ruby_version = "< #{Gem.ruby_version}"
        end
      end

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "nokogiri", "1.14.0", "x86_64-linux"
      end

      locked = lock_definition(<<~G, index, lockfile: <<~L, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri", "1.14.0"
      G
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.14.0-x86_64-linux)

        PLATFORMS
          x86_64-linux

        DEPENDENCIES
          nokogiri (= 1.14.0)
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "nokogiri", "1.14.0"
        c.checksum index, "nokogiri", "1.14.0", "x86_64-linux"
      end

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.14.0)
            nokogiri (1.14.0-x86_64-linux)

        PLATFORMS
          x86_64-linux

        DEPENDENCIES
          nokogiri (= 1.14.0)
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "automatically fixes the lockfile when only ruby platform locked, and adding a dependency with subdependencies not valid for ruby" do
    simulate_platform "x86_64-linux" do
      index = build_index do
        gem "sorbet", "0.5.10160" do
          dep "sorbet-static", "= 0.5.10160"
        end
        gem "sorbet-static", "0.5.10160", "x86_64-linux"
      end

      locked = lock_definition(<<~G, index, lockfile: <<~L)
        source "https://gem.repo4"

        gem "sorbet"
      G
        GEM
          remote: https://gem.repo4/
          specs:

        PLATFORMS
          ruby

        DEPENDENCIES

        BUNDLED WITH
          #{Bundler::VERSION}
      L

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            sorbet (0.5.10160)
              sorbet-static (= 0.5.10160)
            sorbet-static (0.5.10160-x86_64-linux)

        PLATFORMS
          x86_64-linux

        DEPENDENCIES
          sorbet

        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "locks specific platforms automatically" do
    simulate_platform "x86_64-linux" do
      index = build_index do
        gem "nokogiri", "1.14.0"
        gem "nokogiri", "1.14.0", "x86_64-linux"
        gem "nokogiri", "1.14.0", "arm-linux"
        gem "nokogiri", "1.14.0", "x64-mingw-ucrt"
        gem "nokogiri", "1.14.0", "java"
        gem "sorbet-static", "0.5.10696", "x86_64-linux"
        gem "sorbet-static", "0.5.10696", "universal-darwin-22"
      end

      locked = lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "nokogiri"
      G

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "nokogiri", "1.14.0"
        c.checksum index, "nokogiri", "1.14.0", "arm-linux"
        c.checksum index, "nokogiri", "1.14.0", "x86_64-linux"
      end

      # locks all compatible platforms, excluding Java and Windows
      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.14.0)
            nokogiri (1.14.0-arm-linux)
            nokogiri (1.14.0-x86_64-linux)

        PLATFORMS
          arm-linux
          ruby
          x86_64-linux

        DEPENDENCIES
          nokogiri
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L

      locked = lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "sorbet-static"
      G

      checksums.delete "nokogiri", "arm-linux"
      checksums.checksum index, "sorbet-static", "0.5.10696", "universal-darwin-22"
      checksums.checksum index, "sorbet-static", "0.5.10696", "x86_64-linux"

      # locks only platforms compatible with all gems in the bundle
      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.14.0)
            nokogiri (1.14.0-x86_64-linux)
            sorbet-static (0.5.10696-universal-darwin-22)
            sorbet-static (0.5.10696-x86_64-linux)

        PLATFORMS
          universal-darwin-22
          x86_64-linux

        DEPENDENCIES
          nokogiri
          sorbet-static
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "does not fail when a platform variant is incompatible with the current ruby and another equivalent platform specific variant is part of the resolution" do
    current_minor = current_ruby_minor

    index = build_index do
      gem "nokogiri", "1.15.5"
      gem "nokogiri", "1.15.5", "x86_64-linux" do
        self.required_ruby_version = "< #{current_minor}.dev"
      end
      gem "sass-embedded", "1.69.5"
      gem "sass-embedded", "1.69.5", "x86_64-linux-gnu"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "nokogiri", "1.15.5"
      c.checksum index, "sass-embedded", "1.69.5"
      c.checksum index, "sass-embedded", "1.69.5", "x86_64-linux-gnu"
    end

    simulate_platform "x86_64-linux" do
      locked = lock_definition(<<~G, index, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "sass-embedded"
      G

      # locks all compatible platforms, excluding Java and Windows
      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.15.5)
            sass-embedded (1.69.5)
            sass-embedded (1.69.5-x86_64-linux-gnu)

        PLATFORMS
          ruby
          x86_64-linux

        DEPENDENCIES
          nokogiri
          sass-embedded
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "does not add ruby platform gem if it brings extra dependencies not resolved originally" do
    index = build_index do
      gem "nokogiri", "1.15.5" do
        dep "mini_portile2", "~> 2.8.2"
      end
      gem "nokogiri", "1.15.5", "x86_64-linux"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "nokogiri", "1.15.5", "x86_64-linux"
    end

    simulate_platform "x86_64-linux" do
      locked = lock_definition(<<~G, index, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri"
      G

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            nokogiri (1.15.5-x86_64-linux)

        PLATFORMS
          x86_64-linux

        DEPENDENCIES
          nokogiri
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  ["x86_64-linux", "x86_64-linux-musl"].each do |host_platform|
    it "adds current musl platform on #{host_platform}" do
      index = build_index do
        gem "rcee_precompiled", "0.5.0", "x86_64-linux"
        gem "rcee_precompiled", "0.5.0", "x86_64-linux-musl"
      end

      simulate_platform host_platform do
        locked = lock_definition(<<~G, index)
          source "https://gem.repo4"

          gem "rcee_precompiled", "0.5.0"
        G

        checksums = checksums_section(bundler_checksum: false) do |c|
          c.checksum index, "rcee_precompiled", "0.5.0", "x86_64-linux"
          c.checksum index, "rcee_precompiled", "0.5.0", "x86_64-linux-musl"
        end

        expect(locked).to eq(<<~L)
          GEM
            remote: https://gem.repo4/
            specs:
              rcee_precompiled (0.5.0-x86_64-linux)
              rcee_precompiled (0.5.0-x86_64-linux-musl)

          PLATFORMS
            x86_64-linux
            x86_64-linux-musl

          DEPENDENCIES
            rcee_precompiled (= 0.5.0)
          #{checksums}
          BUNDLED WITH
            #{Bundler::VERSION}
        L
      end
    end
  end

  it "adds current musl platform, when there are also gnu variants" do
    index = build_index do
      gem "rcee_precompiled", "0.5.0", "x86_64-linux-gnu"
      gem "rcee_precompiled", "0.5.0", "x86_64-linux-musl"
    end

    simulate_platform "x86_64-linux-musl" do
      locked = lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "rcee_precompiled", "0.5.0"
      G

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "rcee_precompiled", "0.5.0", "x86_64-linux-gnu"
        c.checksum index, "rcee_precompiled", "0.5.0", "x86_64-linux-musl"
      end

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            rcee_precompiled (0.5.0-x86_64-linux-gnu)
            rcee_precompiled (0.5.0-x86_64-linux-musl)

        PLATFORMS
          x86_64-linux-gnu
          x86_64-linux-musl

        DEPENDENCIES
          rcee_precompiled (= 0.5.0)
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "does not add current platform if there's an equivalent less specific platform among the ones resolved" do
    index = build_index do
      gem "rcee_precompiled", "0.5.0", "universal-darwin"
    end

    simulate_platform "x86_64-darwin-15" do
      locked = lock_definition(<<~G, index)
        source "https://gem.repo4"

        gem "rcee_precompiled", "0.5.0"
      G

      checksums = checksums_section(bundler_checksum: false) do |c|
        c.checksum index, "rcee_precompiled", "0.5.0", "universal-darwin"
      end

      expect(locked).to eq(<<~L)
        GEM
          remote: https://gem.repo4/
          specs:
            rcee_precompiled (0.5.0-universal-darwin)

        PLATFORMS
          universal-darwin

        DEPENDENCIES
          rcee_precompiled (= 0.5.0)
        #{checksums}
        BUNDLED WITH
          #{Bundler::VERSION}
      L
    end
  end

  it "does not remove generic platform gems locked for a specific platform from lockfile when unlocking an unrelated gem" do
    index = build_index do
      gem "ffi", "1.0"
      gem "ffi", "1.0", "x86_64-linux"
      gem "nokogiri", "1.0"
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          ffi (1.0)
          nokogiri (1.0)

      PLATFORMS
        x86_64-linux

      DEPENDENCIES
        ffi
        nokogiri

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    simulate_platform "x86_64-linux" do
      locked = lock_definition(<<~G, index, lockfile: original_lockfile, unlock: { gems: ["nokogiri"] })
        source "https://gem.repo4"

        gem "ffi"
        gem "nokogiri"
      G

      expect(locked).to eq(original_lockfile)
    end
  end

  it "does not remove generic platform gems locked for a specific platform from lockfile when unlocking an unrelated gem, and variants for other platform also locked" do
    index = build_index do
      gem "ffi", "1.0"
      gem "ffi", "1.0", "x86_64-linux"
      gem "ffi", "1.0", "java"
      gem "nokogiri", "1.0"
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          ffi (1.0)
          ffi (1.0-java)
          nokogiri (1.0)

      PLATFORMS
        java
        x86_64-linux

      DEPENDENCIES
        ffi
        nokogiri

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    simulate_platform "x86_64-linux" do
      locked = lock_definition(<<~G, index, lockfile: original_lockfile, unlock: { gems: ["nokogiri"] })
        source "https://gem.repo4"

        gem "ffi"
        gem "nokogiri"
      G

      expect(locked).to eq(original_lockfile)
    end
  end

  it "does not remove platform specific gems from lockfile when using a ruby version that does not match their ruby requirements, since they may be useful in other rubies" do
    current_minor = current_ruby_minor

    index = build_index do
      gem "google-protobuf", "3.25.5"
      gem "google-protobuf", "3.25.5", "x86_64-linux" do
        self.required_ruby_version = "< #{current_minor}.dev"
      end
    end

    original_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          google-protobuf (3.25.5)
          google-protobuf (3.25.5-x86_64-linux)

      PLATFORMS
        ruby
        x86_64-linux

      DEPENDENCIES
        google-protobuf (~> 3.0)

      BUNDLED WITH
        #{Bundler::VERSION}
    L

    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index, lockfile: original_lockfile, unlock: true)
        source "https://gem.repo4"

        gem "google-protobuf", "~> 3.0"
      G
    end

    expect(locked).to eq(original_lockfile)
  end

  it "does not lock ruby variants when only a java platform is locked" do
    index = build_index do
      gem "ffi", "1.17.4"
      gem "ffi", "1.17.4", "java"
      gem "mini_portile2", "2.8.9"
      gem "racc", "1.8.1"
      gem "racc", "1.8.1", "java"
      gem "nokogiri", "1.19.7" do
        dep "mini_portile2", "~> 2.8.2"
        dep "racc", "~> 1.4"
      end
      gem "nokogiri", "1.19.7", "java" do
        dep "racc", "~> 1.4"
      end
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "ffi", "1.17.4", "java"
      c.checksum index, "nokogiri", "1.19.7", "java"
      c.checksum index, "racc", "1.8.1", "java"
    end

    expected_lockfile = <<~L
      GEM
        remote: https://gem.repo4/
        specs:
          ffi (1.17.4-java)
          nokogiri (1.19.7-java)
            racc (~> 1.4)
          racc (1.8.1-java)

      PLATFORMS
        universal-java

      DEPENDENCIES
        ffi
        nokogiri
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    simulate_platform "universal-java" do
      locked = lock_definition(<<~G, index, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "ffi"
      G

      expect(locked).to eq expected_lockfile

      locked = lock_definition(<<~G, index, lockfile: locked, unlock: { gems: ["ffi"] }, materialize: true)
        source "https://gem.repo4"

        gem "nokogiri"
        gem "ffi"
      G

      expect(locked).to eq expected_lockfile
    end
  end

  it "keeps the ruby variant of a JRuby-only dependency that a native platform needs transitively" do
    index = build_index do
      gem "mini_portile2", "2.8.9"
      gem "nokogiri", "1.19.7" do
        dep "mini_portile2", "~> 2.8.2"
      end
      gem "nokogiri", "1.19.7", "java"
      gem "loofah", "2.24.0" do
        dep "nokogiri", ">= 0"
      end
    end

    locked = simulate_platform "universal-java" do
      lock_definition(<<~G, index) {|definition| definition.add_platform(Gem::Platform.new("x86_64-linux")) }
        source "https://gem.repo4"

        gem "loofah"
        gem "nokogiri", platforms: :jruby
      G
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.checksum index, "loofah", "2.24.0"
      c.checksum index, "mini_portile2", "2.8.9"
      c.checksum index, "nokogiri", "1.19.7"
      c.checksum index, "nokogiri", "1.19.7", "java"
    end

    expect(locked).to eq(<<~L)
      GEM
        remote: https://gem.repo4/
        specs:
          loofah (2.24.0)
            nokogiri
          mini_portile2 (2.8.9)
          nokogiri (1.19.7)
            mini_portile2 (~> 2.8.2)
          nokogiri (1.19.7-java)

      PLATFORMS
        universal-java
        x86_64-linux

      DEPENDENCIES
        loofah
        nokogiri
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end

  it "does not remove existing ruby platform" do
    index = build_index do
      gem "myrack", "0.9.1"
    end

    build_lib "foo", "1.0", path: lib_path("foo") do |s|
      s.add_dependency "myrack", "0.9.1"
    end

    checksums = checksums_section(bundler_checksum: false) do |c|
      c.no_checksum "foo", "1.0"
    end

    locked = lock_definition(<<~G, index, lockfile: <<~L)
      source "https://gem.repo1"
      gem "foo", :path => "#{lib_path("foo")}"
    G
      PATH
        remote: #{lib_path("foo")}
        specs:
          foo (1.0)

      PLATFORMS
        #{lockfile_platforms("ruby")}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L

    checksums.checksum index, "myrack", "0.9.1"

    expect(locked).to eq(<<~L)
      PATH
        remote: #{lib_path("foo")}
        specs:
          foo (1.0)
            myrack (= 0.9.1)

      GEM
        remote: https://gem.repo1/
        specs:
          myrack (0.9.1)

      PLATFORMS
        #{lockfile_platforms("ruby")}

      DEPENDENCIES
        foo!
      #{checksums}
      BUNDLED WITH
        #{Bundler::VERSION}
    L
  end
end
