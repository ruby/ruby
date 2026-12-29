# frozen_string_literal: true

Bundler::TestCase.describe "bundle install with content-addressable gems", :compact_index, rubygems: ">= 4.1.0.a" do
  before { skip_unless_content_addressing_available! }

  it "installs the content-addressed gem when the Ruby ABI matches" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"

      cached_files = Dir.glob(default_bundle_path("cache", "mygem-1.0-*.gem").to_s)
      expect(cached_files.size).to eq(1), "expected exactly one cached gem file, found: #{cached_files}"
      expect(cached_files.first).to match(/mygem-1\.0-[0-9a-f]{8,64}\.gem$/)
      expect(default_bundle_path("cache", "mygem-1.0-x86_64-linux.gem")).not_to exist

      expect(lockfile).to match(/^    mygem \(1\.0-x86_64-linux\)$/)

      content_address = File.basename(cached_files.first, ".gem").rpartition("-").last
      digest = Digest::SHA256.file(cached_files.first).hexdigest
      expect(content_address).to eq(digest[0, content_address.length])

      checksums_enabled = lockfile.match?(/^CHECKSUMS$/)

      expected_content_address_line = +"  mygem (1.0-x86_64-linux) #{content_address} abi=#{current_abi}"
      expected_content_address_line << " sha256=#{digest}" if checksums_enabled
      expect(lockfile).to include("CONTENT ADDRESSES\n#{expected_content_address_line}\n")

      checksums = checksums_section_when_enabled do |c|
        c.checksum(gem_repo2, "mygem", "1.0", "x86_64-linux")
      end
      expect(lockfile).to include(checksums.to_s)
      expect(lockfile).not_to include("(1.0-#{content_address})")
    end
  end

  it "resolves a content-addressed binary from the local cache after a lockfile round-trip" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      cached_file = Dir[default_bundle_path("cache", "mygem-1.0-*.gem").to_s].first
      FileUtils.mkdir_p(bundled_app("vendor/cache"))
      FileUtils.cp(cached_file, bundled_app("vendor/cache"))

      gem_dir = Dir[default_bundle_path("gems", "mygem-1.0-*").to_s].first
      pristine_system_gems
      bundle "install --local"

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
      expect(Dir[default_bundle_path("gems", "mygem-1.0-*").to_s].first).to eq(gem_dir)
    end
  end

  it "falls back to the non-content-addressed gem when the content-addressed gem requires a different Ruby ABI" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{mismatched_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
    end
  end

  it "does not treat a content-addressed suffix as content-addressable when platform metadata is missing" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = "abcdef12"
          s.write "lib/mygem.rb", "MYGEM = '1.0 hex_platform'"
        end
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }, raise_on_error: false
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(err).to include("Could not find gem 'mygem'")
    end
  end

  it "falls back to the non-content-addressed gem when the content-addressed gem is for a different platform" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("arm64-darwin")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
    end
  end

  it "installs the content-addressed gem matching the current platform when multiple platforms are available" do
    simulate_platform "x86_64-linux" do
      build_repo2

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed_linux'"
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("arm64-darwin")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed_darwin'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed_linux"
    end
  end

  it "installs the content-addressed gem even when a more specific non-content-addressed platform gem exists" do
    simulate_platform "arm64-darwin-23" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("arm64-darwin-23")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("arm64-darwin")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
    end
  end

  it "falls back to the pure-ruby gem when the content-addressed gem requires a different Ruby ABI" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.write "lib/mygem.rb", "MYGEM = '1.0 pure_ruby'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{mismatched_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 pure_ruby"
    end
  end

  it "installs the ABI-compatible content-addressed gem when multiple content-addressed gems are available for the same platform" do
    simulate_platform "x86_64-linux" do
      build_repo2

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed_matching_abi'"
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{mismatched_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed_mismatched_abi'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed_matching_abi"
    end
  end

  it "installs the higher non-content-addressed version over a lower content-addressed version" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "2.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '2.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 2.0 not_content_addressed"
    end
  end

  it "falls back to the non-content-addressed gem when all content-addressed gems require a different Ruby ABI" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{mismatched_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed_mismatched_abi_1'"
      end

      second_mismatched_abi = "#{Gem.ruby_version.segments[0] + 2}.0"
      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{second_mismatched_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed_mismatched_abi_2'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
    end
  end

  it "reports the Ruby version requirement when only incompatible content-addressed gems exist" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "other", "1.0"
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{mismatched_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }, raise_on_error: false
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(last_command).to be_failure
      expect(err).to include("every version of mygem depends on Ruby ~> #{mismatched_abi}.0")
      expect(err).not_to include("Could not find gem 'mygem'")
    end
  end

  it "installs a locked content-addressed gem in frozen mode" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"

      pristine_system_gems
      bundle_config "frozen true"
      bundle "install", artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
    end
  end

  it "omits the CHECKSUMS entry when only a content addressable build exists" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "othergem", "1.0"
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"

      cached_file = Dir[default_bundle_path("cache", "mygem-1.0-*.gem").to_s].first
      content_address = File.basename(cached_file, ".gem").rpartition("-").last
      digest = Digest::SHA256.file(cached_file).hexdigest

      expected_content_address_line = +"  mygem (1.0-x86_64-linux) #{content_address} abi=#{current_abi}"
      expected_content_address_line << " sha256=#{digest}" if lockfile.match?(/^CHECKSUMS$/)
      expect(lockfile).to include("CONTENT ADDRESSES\n#{expected_content_address_line}\n")

      expect(lockfile).not_to match(/^  mygem \(1\.0-x86_64-linux\)$/)

      original_lockfile = lockfile
      bundle_config "frozen true"
      bundle "install", artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
      expect(lockfile).to eq(original_lockfile)
    end
  end

  it "fails when the downloaded content-addressed gem hash does not match the filename" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.required_ruby_version = "~> #{current_abi}.0"
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      ca_gem = Dir[gem_repo2("gems", "mygem-1.0-[0-9a-f]*.gem")].first
      non_ca_gem = gem_repo2("gems", "mygem-1.0-x86_64-linux.gem")
      FileUtils.cp non_ca_gem, ca_gem

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }, raise_on_error: false
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(err).to include("content address mismatch")
    end
  end

  context "when several content-addressed gems exist for the locked platform" do
    before do
      build_repo2_with_content_addressed_gems

      gemfile <<~G
        source "https://gem.repo2"

        gem "mygem"
      G
    end

    it "records the resolving Ruby's ABI and locks only its content-addressed gems" do
      simulate_platform "x86_64-linux" do
        bundle_with_content_addressed_gems "install"

        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
        expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n")
        expect(locked_addresses).to eq(addresses(current_abi))

        original_lockfile = lockfile
        pristine_system_gems
        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install"

        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "installs the content-addressed gem for the running Ruby among those a platform row lists, keeping the lockfile" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), ruby_abis: [current_abi, mismatched_abi].sort)
        original_lockfile = lockfile

        bundle_with_content_addressed_gems "install"
        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
        expect(lockfile).to eq(original_lockfile)

        pristine_system_gems
        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install"
        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "falls back to the platform gem in frozen mode under a Ruby ABI the lockfile does not cover, like a locked ruby platform, until that Ruby ABI is locked" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi])
        original_lockfile = lockfile

        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install"

        expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
        expect(lockfile).to eq(original_lockfile)

        bundle_with_content_addressed_gems "lock --add-ruby-abi #{current_abi}"
        bundle_with_content_addressed_gems "install"
        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
      end
    end

    it "falls back to the platform gem in frozen mode under a Ruby ABI the lockfile does not cover when the lockfile has its checksum" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi], checksums: true)
        original_lockfile = lockfile

        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install"

        expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "does not fall back in frozen mode to a platform gem the lockfile has no checksum for" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi], checksums: true, platform_checksum: false)
        original_lockfile = lockfile

        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install", raise_on_error: false

        expect(last_command).to be_failure
        expect(err).to include("Your lockfile has no checksum for mygem-1.0-x86_64-linux")
        expect(out).not_to include("Fetching mygem")
        expect(the_bundle).not_to include_gems "mygem 1.0"
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "does not fall back in frozen mode to a cached platform gem the lockfile has no checksum for" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi], checksums: true, platform_checksum: false)
        original_lockfile = lockfile
        FileUtils.mkdir_p bundled_app("vendor/cache")
        FileUtils.cp gem_repo2("gems", "mygem-1.0-x86_64-linux.gem"), bundled_app("vendor/cache")

        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install --local", raise_on_error: false

        expect(last_command).to be_failure
        expect(err).to include("Your lockfile has no checksum for mygem-1.0-x86_64-linux")
        expect(the_bundle).not_to include_gems "mygem 1.0"
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "does not install a content-addressed gem in frozen mode in place of a ruby gem the lockfile locks only to ruby" do
      simulate_platform "x86_64-linux" do
        lockfile <<~L
          GEM
            remote: https://gem.repo2/
            specs:
              mygem (1.0)

          PLATFORMS
            ruby

          DEPENDENCIES
            mygem

          CHECKSUMS
            mygem (1.0) sha256=#{checksum_digest(gem_repo2, "mygem", "1.0")}

          BUNDLED WITH
             #{Bundler::VERSION}
        L
        original_lockfile = lockfile

        bundle_config "frozen true"
        bundle_with_content_addressed_gems "install", raise_on_error: false

        expect(last_command).to be_failure
        expect(err).to include("Your lockfile has no checksum for mygem-1.0-#{current_address}")
        expect(out).not_to include("Fetching mygem")
        expect(Dir[default_bundle_path("gems", "mygem-*").to_s]).to be_empty
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "drops an untagged locked content address the source no longer offers on an online resolution, but keeps it offline" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses({ "0000000000000000" => nil }.merge(addresses(current_abi)), ruby_abis: [current_abi])
        bundle_with_content_addressed_gems "install"

        bundle_with_content_addressed_gems "lock --add-ruby-abi #{mismatched_abi} --local", raise_on_error: false
        expect(locked_addresses).to include("0000000000000000" => nil)

        bundle_with_content_addressed_gems "lock --add-ruby-abi #{mismatched_abi}"
        expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
      end
    end

    context "when the lockfile predates the RUBY ABIS section" do
      ["4.0.0", "4.1.0.beta1"].each do |bundled_with|
        it "locks the content-addressed gem when `bundle update --bundler` upgrades a lockfile without content addresses from Bundler #{bundled_with}" do
          simulate_platform "x86_64-linux" do
            update_repo2 { build_gem "bundler", Bundler::VERSION }
            lockfile_with_content_addresses(bundled_with: bundled_with)

            bundle_with_content_addressed_gems "update --bundler"

            expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
            expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n")
            expect(locked_addresses).to eq(addresses(current_abi))
          end
        end
      end

      it "installs the content-addressed gem a beta locked for the running Ruby in frozen mode, keeping the lockfile" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses({ current_address => nil })
          original_lockfile = lockfile

          bundle_config "frozen true"
          bundle_with_content_addressed_gems "install"

          expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
          expect(lockfile).to eq(original_lockfile)
        end
      end

      it "installs the multi-ABI gem in frozen mode when a beta locked only another Ruby's content-addressed gem" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses({ mismatched_address => nil }, checksums: true)
          original_lockfile = lockfile

          bundle_config "frozen true"
          bundle_with_content_addressed_gems "install"

          expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
          expect(lockfile).to eq(original_lockfile)
        end
      end

      it "re-resolves once to record the running Ruby's ABI and its content-addressed gem, then finds no changes" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses({ mismatched_address => nil })

          bundle_with_content_addressed_gems "install"

          expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
          expect(lockfile.scan(/^    mygem \(1\.0-x86_64-linux\)$/).size).to eq(1)
          expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n")
          expect(locked_addresses).to eq(addresses(current_abi))

          original_lockfile = lockfile
          bundle_with_content_addressed_gems "install --verbose"

          expect(out).to include("Found no changes, using resolution from the lockfile")
          expect(lockfile).to eq(original_lockfile)
        end
      end

      it "records the running Ruby's ABI instead of falling back to the ruby gem" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses({ mismatched_address => nil }, ruby_gem: true)

          bundle_with_content_addressed_gems "install"

          expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
          expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n")
          expect(locked_addresses).to eq(addresses(current_abi))
        end
      end
    end

    it "records the running Ruby's ABI again once older RubyGems dropped the RUBY ABIS section" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(current_abi, mismatched_abi))

        bundle_with_content_addressed_gems "install"

        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
        expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n")
        expect(locked_addresses).to eq(addresses(current_abi))
      end
    end

    context "when resolving locally" do
      it "fails under an uncovered Ruby ABI without touching the lockfile, until an online install locks its gems" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi])
          original_lockfile = lockfile

          bundle_with_content_addressed_gems "install --local", raise_on_error: false

          expect(last_command).to be_failure
          expect(err).to include("Could not find mygem-1.0-x86_64-linux in locally installed gems")
          expect(lockfile).to eq(original_lockfile)

          bundle_with_content_addressed_gems "install"

          expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
          expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n  #{mismatched_abi}\n")
          expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
        end
      end

      it "records the running Ruby's ABI and its already installed content-addressed gem" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses(addresses(current_abi), ruby_abis: [current_abi])
          bundle_with_content_addressed_gems "install"

          lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi])
          bundle_with_content_addressed_gems "install --local"

          expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
          expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n  #{mismatched_abi}\n")
          expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))

          original_lockfile = lockfile
          bundle_with_content_addressed_gems "install --local --verbose"

          expect(out).to include("Found no changes, using resolution from the lockfile")
          expect(lockfile).to eq(original_lockfile)
        end
      end
    end

    context "when the Gemfile has a ruby directive" do
      def install_with_ruby_directive(directive)
        lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), ruby_abis: [current_abi, mismatched_abi].sort, ruby_version: Bundler::RubyVersion.system.to_s)

        gemfile <<~G
          source "https://gem.repo2"

          #{directive}
          gem "mygem"
        G

        bundle_with_content_addressed_gems "install"
      end

      {
        "an exact version" => -> { %(ruby "#{RUBY_VERSION}") },
        "a pessimistic patch constraint" => -> { %(ruby "~> #{current_abi}.0") },
        "a range ending before the next Ruby" => -> { %(ruby ">= #{current_abi}.0", "< #{mismatched_abi}") },
      }.each do |kind, directive|
        it "drops the content addresses for the Ruby ABIs #{kind} rules out" do
          simulate_platform "x86_64-linux" do
            install_with_ruby_directive instance_exec(&directive)

            expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
            expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n")
            expect(locked_addresses).to eq(addresses(current_abi))
          end
        end
      end

      it "keeps the content addresses for every Ruby ABI the directive allows" do
        simulate_platform "x86_64-linux" do
          install_with_ruby_directive %(ruby ">= #{current_abi}.0", "< #{mismatched_abi}.1")

          expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
          expect(lockfile).to include("RUBY ABIS\n  #{current_abi}\n  #{mismatched_abi}\n")
          expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
        end
      end

      it "checks the directive against the locked Ruby ABIs at boot without loading the resolver" do
        simulate_platform "x86_64-linux" do
          install_with_ruby_directive %(ruby "#{RUBY_VERSION}")

          ruby "require 'bundler/setup'; puts defined?(Gem::PubGrub).inspect"
          expect(out).to eq("nil")
        end
      end
    end
  end

  it "falls back to the locked ruby gem in frozen mode under a Ruby ABI the lockfile does not cover, without a platform warning" do
    simulate_platform "x86_64-linux" do
      build_repo2_with_content_addressed_gems(platform_gem: false)

      gemfile <<~G
        source "https://gem.repo2"

        gem "mygem"
      G

      lockfile_with_content_addresses(addresses(mismatched_abi), ruby_gem: true, ruby_abis: [mismatched_abi])
      original_lockfile = lockfile

      bundle_config "frozen true"
      bundle_with_content_addressed_gems "install"

      expect(err).not_to include("platform specific gems are getting installed")
      expect(the_bundle).to include_gems "mygem 1.0"
      expect(lockfile).to eq(original_lockfile)
    end
  end

  context "when the lockfile has checksums but a content-addressed row has no digest" do
    before do
      build_repo2_with_content_addressed_gems(platform_gem: false)

      gemfile <<~G
        source "https://gem.repo2"

        gem "mygem"
      G
    end

    [:current_address, :mismatched_address].each do |digestless|
      it "refuses a frozen install when the row for #{digestless == :current_address ? "the running" : "another"} Ruby ABI has no digest" do
        simulate_platform "x86_64-linux" do
          lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), checksums: true, platform_checksum: false, without_digests: [send(digestless)], ruby_abis: [current_abi, mismatched_abi].sort)

          bundle_config "frozen true"
          bundle_with_content_addressed_gems "install", raise_on_error: false

          expect(err).to include("Your lockfile has an empty CHECKSUMS entry for \"mygem\", but can't be updated because frozen mode is set")
          expect(out).not_to include("Installing mygem")
        end
      end
    end

    it "fills the digest of every content-addressed row when not frozen" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), checksums: true, platform_checksum: false, without_digests: [mismatched_address], ruby_abis: [current_abi, mismatched_abi].sort)

        bundle_with_content_addressed_gems "install"

        expect(the_bundle).to include_gems "mygem 1.0 content_addressed"
        addresses(current_abi, mismatched_abi).each do |address, ruby_abi|
          expect(lockfile).to include("#{address} abi=#{ruby_abi} sha256=#{checksum_digest(gem_repo2, "mygem", "1.0", address)}\n")
        end
      end
    end

    it "fills the digest of every content-addressed row with `bundle lock --add-checksums`" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), checksums: true, platform_checksum: false, without_digests: [current_address, mismatched_address], ruby_abis: [current_abi, mismatched_abi].sort)

        bundle_with_content_addressed_gems "lock --add-checksums"

        addresses(current_abi, mismatched_abi).each do |address, ruby_abi|
          expect(lockfile).to include("#{address} abi=#{ruby_abi} sha256=#{checksum_digest(gem_repo2, "mygem", "1.0", address)}\n")
        end
      end
    end

    it "does not resolve again on every `Bundler.setup` while offline" do
      simulate_platform "x86_64-linux" do
        lockfile_with_content_addresses(addresses(current_abi), checksums: true, platform_checksum: false, ruby_abis: [current_abi])
        bundle_with_content_addressed_gems "install"

        lockfile_with_content_addresses(addresses(current_abi), checksums: true, platform_checksum: false, without_digests: [current_address], ruby_abis: [current_abi])
        original_lockfile = lockfile

        2.times do
          ruby "require 'bundler'; Bundler.setup"
          expect(out).not_to include("Resolving dependencies...")
        end
        expect(lockfile).to eq(original_lockfile)
      end
    end
  end

  it "refuses a frozen install when a content-addressed row has no digest even though the platform gem has one" do
    simulate_platform "x86_64-linux" do
      build_repo2_with_content_addressed_gems

      gemfile <<~G
        source "https://gem.repo2"

        gem "mygem"
      G

      lockfile_with_content_addresses(addresses(current_abi), checksums: true, without_digests: [current_address], ruby_abis: [current_abi])

      bundle_config "frozen true"
      bundle_with_content_addressed_gems "install", raise_on_error: false

      expect(err).to include("Your lockfile has an empty CHECKSUMS entry for \"mygem\", but can't be updated because frozen mode is set")
      expect(out).not_to include("Installing mygem")
    end
  end

  it "does not fall back to a ruby gem the lockfile does not lock in frozen mode under a Ruby ABI the lockfile does not cover" do
    simulate_platform "x86_64-linux" do
      build_repo2_with_content_addressed_gems(platform_gem: false)

      gemfile <<~G
        source "https://gem.repo2"

        gem "mygem"
      G

      lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi])
      original_lockfile = lockfile

      bundle_config "frozen true"
      bundle_with_content_addressed_gems "install", raise_on_error: false

      expect(last_command).to be_failure
      expect(err).to include("mygem-1.0-#{mismatched_address} requires ruby version ~> #{mismatched_abi}.0")
      expect(the_bundle).not_to include_gems "mygem 1.0"
      expect(lockfile).to eq(original_lockfile)
    end
  end
end

Bundler::TestCase.describe "bundle install with content-addressable gems invisible to pre-4.1 RubyGems clients", :compact_index, rubygems: ">= 4.1.0.a" do
  before do
    skip "A prerelease Ruby does not satisfy the ~> X.Y.0 ABI pin of content-addressed gems" if Gem.ruby_version.prerelease?
  end

  it "installs content-addressed gems constrained so older clients refuse them" do
    simulate_platform "x86_64-linux" do
      build_repo2 do
        build_gem "mygem", "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
          s.write "lib/mygem.rb", "MYGEM = '1.0 not_content_addressed'"
        end
      end

      build_gem "mygem", "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{current_abi}.0"
        s.write "lib/mygem.rb", "MYGEM = '1.0 content_addressed'"
      end

      install_gemfile <<~G, artifice: "compact_index_v2", env: { "BUNDLER_SPEC_GEM_REPO" => gem_repo2.to_s }
        source "https://gem.repo2"

        gem "mygem"
      G

      expect(the_bundle).to include_gems "mygem 1.0 content_addressed"

      expect(Dir[default_bundle_path("specifications", "mygem-1.0-*.gemspec").to_s]).to be_empty

      installed_gemspec = Dir[default_bundle_path("specifications", current_abi, "mygem-1.0-*.gemspec").to_s].first
      expect(installed_gemspec).not_to be_nil
      spec = Gem::Specification.load(installed_gemspec)

      expect(spec.required_rubygems_version).to eq(Gem::Requirement.new(">= 4.1.0.a"))
      expect(spec.required_rubygems_version.satisfied_by?(Gem::Version.new("4.0.9"))).to be false
      expect(spec.required_rubygems_version.satisfied_by?(Gem.rubygems_version)).to be true
    end
  end
end

Bundler::TestCase.describe "content-addressed lockfiles on older RubyGems", :compact_index, rubygems: "< 4.1.0.a" do
  before do
    skip_unless_content_addressing_available!
    build_repo2_with_content_addressed_gems

    gemfile <<~G
      source "https://gem.repo2"
      gem "mygem"
    G

    lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), checksums: true, ruby_abis: [current_abi, mismatched_abi].sort)
  end

  it "installs the multi-ABI gem without confusing the checksum with its content-addressed counterpart" do
    simulate_platform "x86_64-linux" do
      bundle "install"

      expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
      [current_abi, mismatched_abi].each do |ruby_abi|
        address = addresses_by_abi.fetch(ruby_abi)
        checksum = checksum_digest(gem_repo2, "mygem", "1.0", address)
        expect(lockfile).to include("#{address} abi=#{ruby_abi} sha256=#{checksum}")
      end
      expect(Bundler::LockfileParser.new(lockfile).ruby_abis).to include(current_abi, mismatched_abi)

      bundle "check"
      expect(out).to include("The Gemfile's dependencies are satisfied")
    end
  end

  it "keeps the lockfile unchanged when installing the multi-ABI fallback in frozen mode" do
    simulate_platform "x86_64-linux" do
      original_lockfile = lockfile
      bundle_config "frozen true"

      bundle "install"

      expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
      expect(lockfile).to eq(original_lockfile)
    end
  end

  it "does not lock the running Ruby's ABI when the lockfile does not cover it" do
    simulate_platform "x86_64-linux" do
      lockfile_with_content_addresses(addresses(mismatched_abi), ruby_abis: [mismatched_abi])
      original_lockfile = lockfile

      bundle "install"

      expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
      expect(lockfile).to eq(original_lockfile)
    end
  end

  context "when the Gemfile has a ruby directive" do
    before do
      lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), ruby_abis: [current_abi, mismatched_abi].sort, ruby_version: Bundler::RubyVersion.system.to_s)

      gemfile <<~G
        source "https://gem.repo2"
        ruby "#{RUBY_VERSION}"
        gem "mygem"
      G
    end

    it "keeps the locked Ruby ABIs the directive rules out" do
      simulate_platform "x86_64-linux" do
        original_lockfile = lockfile

        bundle "install"

        expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
        expect(lockfile).to eq(original_lockfile)
      end
    end

    it "installs in frozen mode despite the locked Ruby ABIs the directive rules out" do
      simulate_platform "x86_64-linux" do
        original_lockfile = lockfile
        bundle_config "frozen true"

        bundle "install"

        expect(the_bundle).to include_gems "mygem 1.0 not_content_addressed"
        expect(lockfile).to eq(original_lockfile)
      end
    end
  end
end

Bundler::TestCase.describe "content-addressed lockfiles on older RubyGems when resolving again", :compact_index, rubygems: "< 4.1.0.a" do
  before do
    skip_unless_content_addressing_available!

    build_repo2 do
      %w[mygem othergem ca_only].each {|name| build_gem name, "1.0" }

      %w[mygem othergem].each do |name|
        build_gem name, "1.0" do |s|
          s.platform = Gem::Platform.new("x86_64-linux")
        end
      end
    end

    %w[mygem othergem ca_only].product([current_abi, mismatched_abi]) do |name, ruby_abi|
      build_gem name, "1.0", content_addressable: true, path: gem_repo2("gems") do |s|
        s.platform = Gem::Platform.new("x86_64-linux")
        s.required_ruby_version = "~> #{ruby_abi}.0"
      end
    end

    lockfile_with_content_addresses(addresses(current_abi, mismatched_abi), ruby_abis: [current_abi, mismatched_abi].sort)
  end

  def gemfile_with(*dependencies)
    gemfile <<~G
      source "https://gem.repo2"
      gem "mygem"
      #{dependencies.map {|name| "gem #{name.inspect}\n" }.join}
    G
  end

  def lockfile_with_platform_gems(*names)
    rows = names.flat_map do |name|
      addresses(current_abi, mismatched_abi, name: name).map {|address, ruby_abi| "  #{name} (1.0-x86_64-linux) #{address} abi=#{ruby_abi}\n" }
    end

    lockfile <<~L
      GEM
        remote: https://gem.repo2/
        specs:
      #{names.map {|name| "    #{name} (1.0-x86_64-linux)\n" }.join}
      PLATFORMS
        x86_64-linux

      DEPENDENCIES
      #{names.map {|name| "  #{name}\n" }.join}
      CONTENT ADDRESSES
      #{rows.sort.join}
      RUBY ABIS
      #{[current_abi, mismatched_abi].sort.map {|ruby_abi| "  #{ruby_abi}\n" }.join}
      BUNDLED WITH
         #{Bundler::VERSION}
    L
  end

  it "drops the Ruby ABIs once a gem loses the content addresses locked for it" do
    simulate_platform "x86_64-linux" do
      lockfile_with_platform_gems "mygem", "othergem"
      gemfile_with "othergem"

      bundle "update othergem"

      expect(lockfile).not_to include("RUBY ABIS")
      expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
    end
  end

  it "drops the Ruby ABIs once a locked platform gem falls back to its ruby variant" do
    simulate_platform "x86_64-linux" do
      lockfile_with_platform_gems "mygem", "ca_only"
      gemfile_with "ca_only", "myrack"

      bundle "install"

      expect(lockfile).to include("    ca_only (1.0)\n")
      expect(lockfile).not_to include("RUBY ABIS")
      expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
    end
  end

  it "drops the Ruby ABIs when adding a platform gem" do
    simulate_platform "x86_64-linux" do
      gemfile_with "othergem"

      bundle "install"

      expect(lockfile).not_to include("RUBY ABIS")
      expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
    end
  end

  it "keeps the Ruby ABIs when adding a gem for the ruby platform" do
    simulate_platform "x86_64-linux" do
      gemfile_with "myrack"

      bundle "install"

      expect(lockfile).to include("RUBY ABIS\n  #{[current_abi, mismatched_abi].sort.join("\n  ")}\n")
      expect(locked_addresses).to eq(addresses(current_abi, mismatched_abi))
    end
  end
end
