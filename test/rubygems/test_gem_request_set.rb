# frozen_string_literal: true

require_relative "helper"
require "rubygems/request_set"

class TestGemRequestSet < Gem::TestCase
  def setup
    super

    Gem::RemoteFetcher.fetcher = @fetcher = Gem::FakeFetcher.new
  end

  def test_gem
    util_spec "a", "2"

    rs = Gem::RequestSet.new
    rs.gem "a", "= 2"

    assert_equal [Gem::Dependency.new("a", "=2")], rs.dependencies
  end

  def test_gem_duplicate
    rs = Gem::RequestSet.new

    rs.gem "a", "1"
    rs.gem "a", "2"

    assert_equal [dep("a", "= 1", "= 2")], rs.dependencies
  end

  def test_import
    rs = Gem::RequestSet.new
    rs.gem "a"

    rs.import [dep("b")]

    assert_equal [dep("a"), dep("b")], rs.dependencies
  end

  def test_install_from_gemdeps
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    done_installing_ran = false

    Gem.done_installing do |_installer, _specs|
      done_installing_ran = true
    end

    rs = Gem::RequestSet.new
    installed = []

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
      io.flush

      result = rs.install_from_gemdeps gemdeps: io.path do |req, _installer|
        installed << req.full_name
      end

      assert_kind_of Array, result # what is supposed to be in here?
    end

    assert_includes installed, "a-2"
    assert_path_exist File.join @gemhome, "gems", "a-2"
    assert_path_exist "gem.deps.rb.lock"

    assert rs.remote
    refute done_installing_ran
  end

  def test_install_from_gemdeps_explain
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
      io.flush

      expected = <<-EXPECTED
Gems to install:
  a-2
      EXPECTED

      actual, _ = capture_output do
        rs.install_from_gemdeps gemdeps: io.path, explain: true
      end
      assert_equal(expected, actual)
    end
  end

  def test_install_from_gemdeps_explain_verbose
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    rs = Gem::RequestSet.new

    verbose = Gem.configuration.verbose
    Gem.configuration.verbose = :really

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
      io.flush

      expected = <<-EXPECTED
Gems to install:
  a-2
      EXPECTED

      actual, _ = capture_output do
        rs.install_from_gemdeps gemdeps: io.path, explain: true
      end
      assert_equal(expected, actual)
    end
  ensure
    Gem.configuration.verbose = verbose
  end

  def test_install_from_gemdeps_install_dir
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    util_clear_gems
    assert_path_not_exist File.join Gem.dir, "gems", "a-2"

    rs = Gem::RequestSet.new
    installed = []

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
    end

    options = {
      gemdeps: "gem.deps.rb",
      install_dir: "#{@gemhome}2",
    }

    rs.install_from_gemdeps options do |req, _installer|
      installed << req.full_name
    end

    assert_includes installed, "a-2"
    assert_path_not_exist File.join Gem.dir, "gems", "a-2"
  end

  def test_install_from_gemdeps_local
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
      io.flush

      assert_raise Gem::UnsatisfiableDependencyError do
        rs.install_from_gemdeps gemdeps: io.path, domain: :local
      end
    end

    refute rs.remote
  end

  def test_install_from_gemdeps_lockfile
    spec_fetcher do |fetcher|
      fetcher.download "a", 1
      fetcher.download "a", 2
      fetcher.download "b", 1, "a" => ">= 0"
    end

    rs = Gem::RequestSet.new
    installed = []

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<-LOCKFILE
GEM
  remote: #{@gem_repo}
  specs:
    a (1)
    b (1)
      a (~> 1.0)

PLATFORMS
  #{Gem::Platform::RUBY}

DEPENDENCIES
  b
      LOCKFILE
    end

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "b"'
    end

    rs.install_from_gemdeps gemdeps: "gem.deps.rb" do |req, _installer|
      installed << req.full_name
    end

    assert_includes installed, "b-1"
    assert_includes installed, "a-1"

    assert_path_exist File.join @gemhome, "specifications", "a-1.gemspec"
    assert_path_exist File.join @gemhome, "specifications", "b-1.gemspec"
  end

  def util_locked_gemdeps(gemdeps, sections, dependencies)
    File.write "gem.deps.rb", gemdeps
    File.write "gem.deps.rb.lock", <<~LOCKFILE
      #{sections.strip}

      PLATFORMS
        #{Gem::Platform::RUBY}

      DEPENDENCIES
      #{dependencies.map {|dep| "  #{dep}" }.join("\n")}
    LOCKFILE

    rs = Gem::RequestSet.new
    rs.load_gemdeps "gem.deps.rb"
    rs
  end

  def test_resolve_lockfile_prefers_locked_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.spec "a", 2
      fetcher.spec "b", 1, "a" => ">= 0"
      fetcher.spec "b", 2, "a" => ">= 0"
    end

    rs = util_locked_gemdeps 'gem "b"', <<~SECTIONS, ["b"]
      GEM
        remote: #{@gem_repo}
        specs:
          a (1)
          b (1)
            a
    SECTIONS

    assert_equal %w[a-1 b-1], rs.resolve.map(&:full_name).sort
  end

  def test_resolve_lockfile_updates_locked_version_that_gemdeps_excludes
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.spec "a", 2
      fetcher.spec "b", 1, "a" => ">= 0"
      fetcher.spec "b", 2, "a" => ">= 0"
    end

    rs = util_locked_gemdeps 'gem "b", ">= 2"', <<~SECTIONS, ["b"]
      GEM
        remote: #{@gem_repo}
        specs:
          a (1)
          b (1)
            a
    SECTIONS

    assert_equal %w[a-1 b-2], rs.resolve.map(&:full_name).sort
  end

  def test_resolve_lockfile_prefers_locked_platform
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.spec "a", 1 do |s|
        s.platform = Gem::Platform.local
      end
    end

    rs = util_locked_gemdeps 'gem "a"', <<~SECTIONS, ["a"]
      GEM
        remote: https://other.example/
        specs:
          a (1)
    SECTIONS

    request = rs.resolve.first

    assert_equal "a-1", request.full_name
    assert_equal "https://other.example/", request.spec.source.uri.to_s
  end

  def test_resolve_lockfile_prefers_locked_path
    _, _, directory = vendor_gem "a", 1

    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.platform = Gem::Platform.local
      end
    end

    rs = util_locked_gemdeps "gem \"a\", path: #{directory.inspect}", <<~SECTIONS, ["a!"]
      PATH
        remote: #{directory}
        specs:
          a (1)
    SECTIONS

    assert_kind_of Gem::Resolver::VendorSpecification, rs.resolve.first.spec
  end

  def test_resolve_lockfile_uses_content_addressed_build_of_locked_gem
    util_set_arch "x86_64-linux"
    util_pin_ruby_to_abi Gem.ruby_abi

    _, _, content_address = util_setup_content_addressable_compact_index_gem "a", 1

    sections = <<~SECTIONS
      GEM
        remote: %s
        specs:
          a (1-x86_64-linux)
    SECTIONS

    rs = util_locked_gemdeps 'gem "a"', format(sections, @gem_repo), ["a"]

    assert_equal content_address, rs.resolve.first.spec.content_address

    rs = util_locked_gemdeps 'gem "a"', format(sections, "https://other.example/"), ["a"]

    assert_kind_of Gem::Resolver::LockSpecification, rs.resolve.first.spec
  ensure
    util_restore_RUBY_VERSION
  end

  def test_install_from_gemdeps_complex_dependencies
    quick_gem("z", 1)
    quick_gem("z", "1.0.1")
    quick_gem("z", "1.0.2")
    quick_gem("z", "1.0.3")
    quick_gem("z", 2)

    spec_fetcher do |fetcher|
      fetcher.download "z", 1
    end

    rs = Gem::RequestSet.new
    installed = []

    File.open "Gemfile.lock", "w" do |io|
      io.puts <<-LOCKFILE
GEM
  remote: #{@gem_repo}
  specs:
    z (1)

PLATFORMS
  #{Gem::Platform::RUBY}

DEPENDENCIES
  z (~> 1.0, >= 1.0.1)
      LOCKFILE
    end

    File.open "testo.gemspec", "w" do |io|
      io.puts <<-LOCKFILE
Gem::Specification.new do |spec|
  spec.name = 'testo'
  spec.version = '1.0.0'
  spec.add_dependency('z', '~> 1.0', '>= 1.0.1')
end
      LOCKFILE
    end

    File.open "Gemfile", "w" do |io|
      io.puts("gemspec")
    end

    rs.install_from_gemdeps gemdeps: "Gemfile" do |req, _installer|
      installed << req.full_name
    end

    assert_includes installed, "z-1.0.3"

    assert_path_exist File.join @gemhome, "specifications", "z-1.0.3.gemspec"
  end

  def test_install_from_gemdeps_version_mismatch
    spec_fetcher do |fetcher|
      fetcher.gem "a", 2
    end

    rs = Gem::RequestSet.new
    installed = []

    File.open "gem.deps.rb", "w" do |io|
      io.puts <<-GEM_DEPS
gem "a"
ruby "0"
      GEM_DEPS

      io.flush

      rs.install_from_gemdeps gemdeps: io.path do |req, _installer|
        installed << req.full_name
      end
    end

    assert_includes installed, "a-2"
  end

  def test_install_from_gemdeps_git_source
    spec_fetcher do |fetcher|
      fetcher.download "a", 2
      fetcher.download "b", 2
      fetcher.download "c", 2
      fetcher.download "d", 2
      fetcher.download "e", 2
    end

    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts <<~GEM_DEPS
        git_source(:example) {|name| "git://example/\#{name}.git" }
        gem "a", git: "git://example/a.git"
        gem "b", github: "example/b"
        gem "c", example: "c"
        git "git://example/d.git" do
          gem "d"
        end
        gem "e"
      GEM_DEPS
    end

    e = assert_raise Gem::OperationNotSupportedError do
      rs.install_from_gemdeps gemdeps: "gem.deps.rb"
    end

    assert_equal "gem.deps.rb uses git sources for a, b, c, d, " \
                 "which `gem install -g` does not support. Use `bundle install` instead.",
                 e.message

    assert_empty Dir[File.join(@gemhome, "specifications", "*.gemspec")]
    assert_path_not_exist File.join @gemhome, "bundler"
    assert_path_not_exist "gem.deps.rb.lock"
  end

  def test_install_from_gemdeps_git_source_not_requested
    spec_fetcher do |fetcher|
      fetcher.download "a", 2
    end

    rs = Gem::RequestSet.new
    installed = []

    File.open "gem.deps.rb", "w" do |io|
      io.puts <<~GEM_DEPS
        gem "a"
        gem "b", git: "git://example/b.git", group: :development
        gem "c", git: "git://example/c.git", platforms: :jruby
      GEM_DEPS
    end

    Gem.stub :ruby_engine, "ruby" do
      rs.install_from_gemdeps gemdeps: "gem.deps.rb", without_groups: [:development] do |req, _installer|
        installed << req.full_name
      end
    end

    assert_equal %w[a-2], installed
  end

  def test_load_gemdeps
    rs = Gem::RequestSet.new

    tf = Tempfile.open "gem.deps.rb" do |io|
      io.puts 'gem "a"'
      io.flush

      gem_deps = rs.load_gemdeps io.path

      assert_kind_of Gem::RequestSet::GemDependencyAPI, gem_deps
      io
    end
    tf.close!

    assert_equal [dep("a")], rs.dependencies

    assert rs.git_set
    assert rs.vendor_set
  end

  def test_load_gemdeps_installing
    rs = Gem::RequestSet.new

    tf = Tempfile.open "gem.deps.rb" do |io|
      io.puts 'ruby "0"'
      io.puts 'gem "a"'
      io.flush

      gem_deps = rs.load_gemdeps io.path, [], true

      assert_kind_of Gem::RequestSet::GemDependencyAPI, gem_deps
      io
    end
    tf.close!

    assert_equal [dep("a")], rs.dependencies
  end

  def test_load_gemdeps_without_groups
    rs = Gem::RequestSet.new

    tf = Tempfile.open "gem.deps.rb" do |io|
      io.puts 'gem "a", :group => :test'
      io.flush

      rs.load_gemdeps io.path, [:test]
      io
    end
    tf.close!

    assert_empty rs.dependencies
  end

  def test_load_gemdeps_with_lockfile_gem_section
    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "b"'
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        GEM
          remote: #{@gem_repo}
          specs:
            a (1)
            b (1)
              a (~> 1.0)
            b (3-x86_64-linux)

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          b
      LOCKFILE
    end

    rs.load_gemdeps "gem.deps.rb"

    assert_equal [dep("b")], rs.dependencies

    lock_set = rs.sets.find {|set| Gem::Resolver::LockSet === set }
    refute_nil lock_set, "LockSet should be created from GEM section"
    assert_equal %w[a-1 b-1 b-3], lock_set.specs.map(&:full_name).sort

    expected = [
      Gem::Platform::RUBY,
      Gem::Platform::RUBY,
      Gem::Platform.new("x86_64-linux"),
    ]

    assert_equal expected, lock_set.specs.sort_by(&:full_name).map(&:platform)

    spec = lock_set.specs.find {|s| s.full_name == "b-1" }

    assert_equal [dep("a", "~> 1.0")], spec.dependencies
  end

  def test_load_gemdeps_with_lockfile_gem_section_multiple_remotes
    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        GEM
          remote: https://gems.example/
          remote: https://other.example/
          specs:
            a (2)

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          a
      LOCKFILE
    end

    rs.load_gemdeps "gem.deps.rb"

    lock_set = rs.sets.find {|set| Gem::Resolver::LockSet === set }
    refute_nil lock_set, "LockSet should be created from GEM section"
    assert_equal %w[a-2], lock_set.specs.map(&:full_name)

    assert_equal %w[https://gems.example/ https://other.example/],
                 lock_set.specs.flat_map {|s| s.sources.map {|src| src.uri.to_s } }
  end

  def test_load_gemdeps_with_lockfile_git_section
    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a", :git => "git://example/a.git"'
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        GIT
          remote: git://example/a.git
          revision: deadbeef
          specs:
            a (2)
              b (>= 3)
              c

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          a!
      LOCKFILE
    end

    rs.load_gemdeps "gem.deps.rb"

    assert_equal [dep("a", "= 2")], rs.dependencies

    git_set = rs.sets.find {|set| Gem::Resolver::GitSet === set }
    refute_nil git_set, "GitSet should be created from GIT section"
    assert_equal %w[a-2], git_set.specs.values.map(&:full_name)

    assert_equal [dep("b", ">= 3"), dep("c")],
                 git_set.specs.values.first.dependencies
  end

  def test_load_gemdeps_with_lockfile_git_section_prerelease
    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a", :git => "git://example/a.git"'
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        GIT
          remote: git://example/a.git
          revision: deadbeef
          specs:
            a (1.0.0.pre1)

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          a!
      LOCKFILE
    end

    rs.load_gemdeps "gem.deps.rb"

    assert_equal [dep("a", "= 1.0.0.pre1")], rs.dependencies
  end

  def test_load_gemdeps_with_lockfile_path_section
    _, _, directory = vendor_gem

    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts "gem \"a\", :path => #{directory.inspect}"
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        PATH
          remote: #{directory}
          specs:
            a (1)

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          a!
      LOCKFILE
    end

    rs.load_gemdeps "gem.deps.rb"

    assert_equal [dep("a", "= 1")], rs.dependencies

    vendor_set = rs.sets.find {|set| Gem::Resolver::VendorSet === set }
    refute_nil vendor_set, "VendorSet should be created from PATH section"
    assert_equal %w[a-1], vendor_set.specs.values.map(&:full_name)
  end

  def test_load_gemdeps_with_lockfile_path_section_newer_than_lockfile
    _, _, directory = vendor_gem "a", 2

    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts "gem \"a\", :path => #{directory.inspect}"
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        PATH
          remote: #{directory}
          specs:
            a (1)

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          a!
      LOCKFILE
    end

    rs.load_gemdeps "gem.deps.rb"

    assert_equal [dep("a", "= 2")], rs.dependencies

    vendor_set = rs.sets.find {|set| Gem::Resolver::VendorSet === set }
    assert_equal %w[a-2], vendor_set.specs.values.map(&:full_name)
    assert_equal %w[a-2], vendor_set.find_all(dep("a", "= 2")).map(&:full_name)
  end

  def test_load_lockfile_does_not_load_plugins_for_a_plugin_source_section
    require "bundler"
    require "bundler/plugin"

    plugin = File.join @tempdir, ".bundle", "plugin", "plugins", "example"
    loaded = File.join @tempdir, "plugin-was-loaded"

    FileUtils.mkdir_p File.join(plugin, "lib")

    File.open File.join(@tempdir, "Gemfile"), "w" do |io|
      io.puts 'source "https://rubygems.org"'
    end

    File.open File.join(plugin, "plugins.rb"), "w" do |io|
      io.puts "File.write #{loaded.dump}, \"loaded\""
      io.puts "class ExampleSource"
      io.puts "  include Bundler::Plugin::API::Source"
      io.puts "end"
      io.puts 'Bundler::Plugin::API.source("example_type", ExampleSource)'
    end

    File.open File.join(@tempdir, ".bundle", "plugin", "index"), "w" do |io|
      io.puts <<~INDEX
        ---
        commands:
        hooks:
        load_paths:
          example:
          - plugins/example/lib
        plugin_paths:
          example: plugins/example
        sources:
          example_type: example
      INDEX
    end

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts <<~LOCKFILE
        PLUGIN SOURCE
          remote: https://gems.example/
          type: example_type
          specs:
            a (1)

        PLATFORMS
          #{Gem::Platform::RUBY}

        DEPENDENCIES
          a!
      LOCKFILE
    end

    Bundler::Plugin.reset!

    rs = Gem::RequestSet.new
    rs.load_lockfile "gem.deps.rb.lock"

    assert_path_not_exist loaded
    assert_equal [dep("a")], rs.dependencies
  ensure
    Bundler::Plugin.reset!
  end

  def test_load_lockfile_keeps_bundler_root_when_it_cannot_be_swapped
    require "bundler"

    previous_root = Bundler.instance_variable_get(:@root)
    Bundler.instance_variable_set(:@root, Pathname.new(@tempdir))

    rs = Gem::RequestSet.new
    def rs.require(*)
      raise LoadError
    end

    assert_raise LoadError do
      rs.load_lockfile "gem.deps.rb.lock"
    end

    assert_equal Pathname.new(@tempdir), Bundler.instance_variable_get(:@root)
  ensure
    Bundler.instance_variable_set(:@root, previous_root)
  end

  def test_load_lockfile_restores_bundler_root_when_parsing_fails
    require "bundler"

    previous_root = Bundler.instance_variable_get(:@root)
    Bundler.instance_variable_set(:@root, Pathname.new(File.join(@tempdir, "elsewhere")))

    File.open "gem.deps.rb.lock", "w" do |io|
      io.puts "<<<<<<< HEAD"
    end

    assert_raise Bundler::LockfileError do
      Gem::RequestSet.new.load_lockfile "gem.deps.rb.lock"
    end

    assert_equal Pathname.new(File.join(@tempdir, "elsewhere")),
                 Bundler.instance_variable_get(:@root)
  ensure
    Bundler.instance_variable_set(:@root, previous_root)
  end

  def test_load_gemdeps_with_missing_lockfile
    rs = Gem::RequestSet.new

    File.open "gem.deps.rb", "w" do |io|
      io.puts 'gem "a"'
    end

    rs.load_gemdeps "gem.deps.rb"

    assert_equal [dep("a")], rs.dependencies
  end

  def test_resolve
    a = util_spec "a", "2", "b" => ">= 2"
    b = util_spec "b", "2"

    rs = Gem::RequestSet.new
    rs.gem "a"

    orig_errors = rs.errors

    res = rs.resolve StaticSet.new([a, b])
    assert_equal 2, res.size

    names = res.map(&:full_name).sort

    assert_equal ["a-2", "b-2"], names

    refute_same orig_errors, rs.errors
  end

  def test_bug_bug_990
    a = util_spec "a", "1.b",  "b" => "~> 1.a"
    b = util_spec "b", "1.b",  "c" => ">= 1"
    c = util_spec "c", "1.1.b"

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.prerelease = true

    res = rs.resolve StaticSet.new([a, b, c])
    assert_equal 3, res.size

    names = res.map(&:full_name).sort

    assert_equal %w[a-1.b b-1.b c-1.1.b], names
  end

  def test_resolve_development
    a = util_spec "a", 1
    spec = Gem::Resolver::SpecSpecification.new nil, a

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.development = true

    res = rs.resolve StaticSet.new [spec]
    assert_equal 1, res.size

    assert rs.resolver.development
    refute rs.resolver.development_shallow
  end

  def test_resolve_development_shallow
    a = util_spec "a", 1 do |s|
      s.add_development_dependency "b"
    end

    b = util_spec "b", 1 do |s|
      s.add_development_dependency "c"
    end

    c = util_spec "c", 1

    a_spec = Gem::Resolver::SpecSpecification.new nil, a
    b_spec = Gem::Resolver::SpecSpecification.new nil, b
    c_spec = Gem::Resolver::SpecSpecification.new nil, c

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.development = true
    rs.development_shallow = true

    res = rs.resolve StaticSet.new [a_spec, b_spec, c_spec]
    assert_equal 2, res.size

    assert rs.resolver.development
    assert rs.resolver.development_shallow
  end

  def test_resolve_git
    name, _, repository, = git_gem

    rs = Gem::RequestSet.new

    tf = Tempfile.open "gem.deps.rb" do |io|
      io.puts <<-GEMS_DEPS_RB
        gem "#{name}", :git => "#{repository}"
      GEMS_DEPS_RB

      io.flush

      rs.load_gemdeps io.path
      io
    end
    tf.close!

    res = rs.resolve
    assert_equal 1, res.size

    names = res.map(&:full_name).sort

    assert_equal %w[a-1], names

    assert_equal [Gem::Resolver::BestSet, Gem::Resolver::GitSet, Gem::Resolver::VendorSet, Gem::Resolver::SourceSet],
                 rs.sets.map(&:class)
  end

  def test_resolve_ignore_dependencies
    a = util_spec "a", "2", "b" => ">= 2"
    b = util_spec "b", "2"

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.ignore_dependencies = true

    res = rs.resolve StaticSet.new([a, b])
    assert_equal 1, res.size

    names = res.map(&:full_name).sort

    assert_equal %w[a-2], names
  end

  def test_resolve_incompatible
    a1 = util_spec "a", 1
    a2 = util_spec "a", 2

    rs = Gem::RequestSet.new
    rs.gem "a", "= 1"
    rs.gem "a", "= 2"

    set = StaticSet.new [a1, a2]

    assert_raise Gem::UnsatisfiableDependencyError do
      rs.resolve set
    end
  end

  def test_resolve_vendor
    a_name, _, a_directory = vendor_gem "a", 1 do |s|
      s.add_dependency "b", "~> 2.0"
    end

    b_name, _, b_directory = vendor_gem "b", 2

    rs = Gem::RequestSet.new

    tf = Tempfile.open "gem.deps.rb" do |io|
      io.puts <<-GEMS_DEPS_RB
        gem "#{a_name}", :path => "#{a_directory}"
        gem "#{b_name}", :path => "#{b_directory}"
      GEMS_DEPS_RB

      io.flush

      rs.load_gemdeps io.path
      io
    end
    tf.close!

    res = rs.resolve
    assert_equal 2, res.size

    names = res.map(&:full_name).sort

    assert_equal ["a-1", "b-2"], names

    assert_equal [Gem::Resolver::BestSet, Gem::Resolver::GitSet, Gem::Resolver::VendorSet, Gem::Resolver::SourceSet],
                 rs.sets.map(&:class)
  end

  def test_sorted_requests
    a = util_spec "a", "2", "b" => ">= 2"
    b = util_spec "b", "2", "c" => ">= 2"
    c = util_spec "c", "2"

    rs = Gem::RequestSet.new
    rs.gem "a"

    rs.resolve StaticSet.new([a, b, c])

    names = rs.sorted_requests.map(&:full_name)
    assert_equal %w[c-2 b-2 a-2], names
  end

  def test_sorted_requests_with_shared_prerelease_dependency
    cc = util_spec "cc", "1.0.0", "aa" => ">= 0", "bb" => ">= 1.0"
    aa = util_spec "aa", "1.0.0", "bb" => ">= 1.1.0.rc1"
    bb = util_spec "bb", "1.0.0"
    bb_pre = util_spec "bb", "1.1.0.rc1"

    rs = Gem::RequestSet.new
    rs.gem "cc"
    rs.resolve StaticSet.new([cc, aa, bb, bb_pre])

    assert_equal %w[bb-1.1.0.rc1 aa-1.0.0 cc-1.0.0], rs.sorted_requests.map(&:full_name)
  end

  def test_install
    done_installing_ran = false

    Gem.done_installing do
      done_installing_ran = true
    end

    spec_fetcher do |fetcher|
      fetcher.download "a", "1", "b" => "= 1"
      fetcher.download "b", "1"
    end

    rs = Gem::RequestSet.new
    rs.gem "a"

    rs.resolve

    reqs       = []
    installers = []

    installed = rs.install({}) do |req, installer|
      reqs       << req
      installers << installer
    end

    assert_equal %w[b-1 a-1], reqs.map(&:full_name)
    assert_equal %w[b-1 a-1],
                 installers.map {|installer| installer.spec.full_name }

    assert_path_exist File.join @gemhome, "specifications", "a-1.gemspec"
    assert_path_exist File.join @gemhome, "specifications", "b-1.gemspec"

    assert_equal %w[b-1 a-1], installed.map(&:full_name)

    assert done_installing_ran
  end

  def test_install_into
    spec_fetcher do |fetcher|
      fetcher.gem "a", "1", "b" => "= 1"
      fetcher.gem "b", "1"
    end

    rs = Gem::RequestSet.new
    rs.gem "a"

    rs.resolve

    installed = rs.install_into @tempdir do
      assert_equal @tempdir, ENV["GEM_HOME"]
    end

    assert_path_exist File.join @tempdir, "specifications", "a-1.gemspec"
    assert_path_exist File.join @tempdir, "specifications", "b-1.gemspec"

    assert_equal %w[b-1 a-1], installed.map(&:full_name)
  end

  def test_install_into_development_shallow
    spec_fetcher do |fetcher|
      fetcher.gem "a", "1" do |s|
        s.add_development_dependency "b", "= 1"
      end

      fetcher.gem "b", "1" do |s|
        s.add_development_dependency "c", "= 1"
      end

      fetcher.spec "c", "1"
    end

    rs = Gem::RequestSet.new
    rs.development         = true
    rs.development_shallow = true
    rs.gem "a"

    rs.resolve

    options = {
      development: true,
      development_shallow: true,
    }

    installed = rs.install_into @tempdir, true, options do
      assert_equal @tempdir, ENV["GEM_HOME"]
    end

    assert_equal %w[a-1 b-1], installed.map(&:full_name).sort
  end

  def test_sorted_requests_development_shallow
    a = util_spec "a", 1 do |s|
      s.add_development_dependency "b"
    end

    b = util_spec "b", 1 do |s|
      s.add_development_dependency "c"
    end

    c = util_spec "c", 1

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.development = true
    rs.development_shallow = true

    a_spec = Gem::Resolver::SpecSpecification.new nil, a
    b_spec = Gem::Resolver::SpecSpecification.new nil, b
    c_spec = Gem::Resolver::SpecSpecification.new nil, c

    rs.resolve StaticSet.new [a_spec, b_spec, c_spec]

    assert_equal %w[b-1 a-1], rs.sorted_requests.map(&:full_name)
  end

  def test_tsort_each_child_development
    a = util_spec "a", 1 do |s|
      s.add_development_dependency "b"
    end

    b = util_spec "b", 1 do |s|
      s.add_development_dependency "c"
    end

    c = util_spec "c", 1

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.development = true
    rs.development_shallow = true

    a_spec = Gem::Resolver::SpecSpecification.new nil, a
    b_spec = Gem::Resolver::SpecSpecification.new nil, b
    c_spec = Gem::Resolver::SpecSpecification.new nil, c

    rs.resolve StaticSet.new [a_spec, b_spec, c_spec]

    a_req = Gem::Resolver::ActivationRequest.new a_spec, nil

    deps = rs.enum_for(:tsort_each_child, a_req).to_a

    assert_equal %w[b], deps.map(&:name)
  end

  def test_tsort_each_child_development_shallow
    a = util_spec "a", 1 do |s|
      s.add_development_dependency "b"
    end

    b = util_spec "b", 1 do |s|
      s.add_development_dependency "c"
    end

    c = util_spec "c", 1

    rs = Gem::RequestSet.new
    rs.gem "a"
    rs.development = true
    rs.development_shallow = true

    a_spec = Gem::Resolver::SpecSpecification.new nil, a
    b_spec = Gem::Resolver::SpecSpecification.new nil, b
    c_spec = Gem::Resolver::SpecSpecification.new nil, c

    rs.resolve StaticSet.new [a_spec, b_spec, c_spec]

    b_req = Gem::Resolver::ActivationRequest.new b_spec, nil

    deps = rs.enum_for(:tsort_each_child, b_req).to_a

    assert_empty deps
  end
end
