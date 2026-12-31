# frozen_string_literal: true

require_relative "helper"

class TestGemResolver < Gem::TestCase
  def make_dep(name, *req)
    Gem::Dependency.new(name, *req)
  end

  def set(*specs)
    source = Gem::Source.new Gem::URI @gem_repo

    specs = specs.map do |spec|
      Gem::Resolver::SpecSpecification.new nil, spec, source
    end

    StaticSet.new(specs)
  end

  def fetched_gemspecs
    @fetcher.paths.grep(/\.gemspec\.rz\z/).map {|path| File.basename(path, ".gemspec.rz") }.uniq.sort
  end

  def assert_resolves_to(expected, resolver)
    actual = resolver.resolve

    exp = expected.sort_by(&:full_name)
    act = actual.map {|a| a.spec.spec }.sort_by(&:full_name)

    msg = "Set of gems was not the same: #{exp.map(&:full_name).inspect} != #{act.map(&:full_name).inspect}"

    assert_equal exp, act, msg
  rescue Gem::DependencyResolutionError => e
    flunk e.message
  end

  def test_self_compose_sets_best_set
    best_set = Gem::Resolver::BestSet.new

    composed = Gem::Resolver.compose_sets best_set

    assert_equal best_set, composed
  end

  def test_self_compose_sets_multiple
    index_set  = Gem::Resolver::IndexSet.new
    vendor_set = Gem::Resolver::VendorSet.new

    composed = Gem::Resolver.compose_sets index_set, vendor_set

    assert_kind_of Gem::Resolver::ComposedSet, composed

    assert_equal [index_set, vendor_set], composed.sets
  end

  def test_self_compose_sets_nest
    index_set  = Gem::Resolver::IndexSet.new
    vendor_set = Gem::Resolver::VendorSet.new

    inner = Gem::Resolver.compose_sets index_set, vendor_set

    current_set = Gem::Resolver::CurrentSet.new

    composed = Gem::Resolver.compose_sets inner, current_set

    assert_kind_of Gem::Resolver::ComposedSet, composed

    assert_equal [index_set, vendor_set, current_set], composed.sets
  end

  def test_self_compose_sets_nil
    index_set = Gem::Resolver::IndexSet.new

    composed = Gem::Resolver.compose_sets index_set, nil

    assert_same index_set, composed

    e = assert_raise ArgumentError do
      Gem::Resolver.compose_sets nil
    end

    assert_equal "one set in the composition must be non-nil", e.message
  end

  def test_self_compose_sets_single
    index_set = Gem::Resolver::IndexSet.new

    composed = Gem::Resolver.compose_sets index_set

    assert_same index_set, composed
  end

  def test_resolve_conservative
    a1_spec = util_spec "a", 1

    a2_spec = util_spec "a", 2 do |s|
      s.add_dependency "b", 2
      s.add_dependency "c"
    end

    b1_spec = util_spec "b", 1
    b2_spec = util_spec "b", 2

    c1_spec = util_spec "c", 1 do |s|
      s.add_dependency "d", 2
    end

    c2_spec = util_spec "c", 2 do |s|
      s.add_dependency "d", 2
    end

    d1_spec = util_spec "d", 1 do |s|
      s.add_dependency "e"
    end

    d2_spec = util_spec "d", 2 do |s|
      s.add_dependency "e"
    end

    e1_spec = util_spec "e", 1
    e2_spec = util_spec "e", 2

    a_dep = make_dep "a", "= 2"
    e_dep = make_dep "e"

    # When requesting to install:
    # a-2, e
    deps = [a_dep, e_dep]

    s = set a1_spec, a2_spec, b1_spec, b2_spec, c1_spec, c2_spec, d1_spec, d2_spec, e1_spec, e2_spec

    res = Gem::Resolver.new deps, s

    # With the following gems already installed:
    # a-1, b-1, c-1, e-1
    res.skip_gems = { "a" => [a1_spec], "b" => [b1_spec], "c" => [c1_spec], "e" => [e1_spec] }

    # Make sure the following gems end up getting used/installed/upgraded:
    # a-2 (upgraded)
    # b-2 (upgraded), specific dependency from a-2
    # c-1 (used, not upgraded), open dependency from a-2
    # d-2 (installed), specific dependency from c-2
    # e-1 (used, not upgraded), open dependency from request
    assert_resolves_to [a2_spec, b2_spec, c1_spec, d2_spec, e1_spec], res
  end

  def test_conservative_upgrades_when_installed_blocked
    # Conservative mode floats the installed (skip) version to the front but
    # keeps newer versions selectable. When the installed version cannot be
    # used because its own dependency is unsatisfiable, the solver backtracks
    # to a newer version instead of failing. This intentionally diverges from
    # Molinillo (which hard-restricted to skip versions and raised) and reaches
    # Bundler's upgrade-over-raise outcome. See the comment in
    # Gem::Resolver#all_versions_for.
    a1_spec = util_spec "a", 1 do |s|
      s.add_dependency "b", ">= 2"
    end
    a2_spec = util_spec "a", 2 do |s|
      s.add_dependency "b", ">= 1"
    end
    b1_spec = util_spec "b", 1

    # b-2 is intentionally absent, so a-1's `b >= 2` cannot be satisfied.
    deps = [make_dep("a", ">= 1")]
    s = set a1_spec, a2_spec, b1_spec

    res = Gem::Resolver.new deps, s
    # a-1 is already installed and satisfies `a >= 1`, so conservative mode
    # prefers it - but it is blocked by the missing b-2, forcing an upgrade.
    res.skip_gems = { "a" => [a1_spec] }

    assert_resolves_to [a2_spec, b1_spec], res
  end

  def test_conservative_prefers_installed_version_over_locked_version
    a1_spec = util_spec "a", 1
    a2_spec = util_spec "a", 2
    a3_spec = util_spec "a", 3

    lock_set = Gem::Resolver::LockSet.new [Gem::Source.new(@gem_repo)]
    lock_set.add "a", "1", Gem::Platform::RUBY

    s = Gem::Resolver.compose_sets lock_set, set(a1_spec, a2_spec, a3_spec)

    res = Gem::Resolver.new [make_dep("a")], s
    res.locked_sets = [lock_set]

    assert_equal %w[a-1], res.resolve.map(&:full_name)

    res = Gem::Resolver.new [make_dep("a")], s
    res.locked_sets = [lock_set]
    res.skip_gems = { "a" => [a2_spec] }

    assert_equal %w[a-2], res.resolve.map(&:full_name)
  end

  def test_resolve_development
    a_spec = util_spec "a", 1 do |s|
      s.add_development_dependency "b"
    end

    b_spec = util_spec "b", 1 do |s|
      s.add_development_dependency "c"
    end

    c_spec = util_spec "c", 1

    a_dep = make_dep "a", "= 1"

    deps = [a_dep]

    s = set a_spec, b_spec, c_spec

    res = Gem::Resolver.new deps, s

    res.development = true

    assert_resolves_to [a_spec, b_spec, c_spec], res
  end

  def test_resolve_development_shallow
    a_spec = util_spec "a", 1 do |s|
      s.add_development_dependency "b"
      s.add_runtime_dependency "d"
    end

    b_spec = util_spec "b", 1 do |s|
      s.add_development_dependency "c"
    end

    c_spec = util_spec "c", 1

    d_spec = util_spec "d", 1 do |s|
      s.add_development_dependency "e"
    end

    e_spec = util_spec "e", 1

    a_dep = make_dep "a", "= 1"

    deps = [a_dep]

    s = set a_spec, b_spec, c_spec, d_spec, e_spec

    res = Gem::Resolver.new deps, s

    res.development = true
    res.development_shallow = true

    assert_resolves_to [a_spec, b_spec, d_spec], res
  end

  def test_resolve_remote_missing_dependency
    @fetcher = Gem::FakeFetcher.new
    Gem::RemoteFetcher.fetcher = @fetcher

    a_dep = make_dep "a", "= 1"

    res = Gem::Resolver.new [a_dep], Gem::Resolver::IndexSet.new

    e = assert_raise Gem::UnsatisfiableDependencyError do
      res.resolve
    end

    refute_empty e.errors
  end

  def test_resolve_index_set_fetches_only_selected_gemspecs
    spec_fetcher do |fetcher|
      %w[1 2 3 4].each do |version|
        fetcher.spec "a", version do |s|
          s.add_dependency "b", ">= 1"
        end
      end
      fetcher.spec "b", 1
      fetcher.spec "b", 2
    end

    res = Gem::Resolver.new [make_dep("a", "= 2")], Gem::Resolver::IndexSet.new

    assert_equal %w[a-2 b-2], res.resolve.map(&:full_name).sort
    assert_equal %w[a-2 b-2], fetched_gemspecs
  end

  def test_resolve_index_set_without_requirement_fetches_only_selected_gemspecs
    spec_fetcher do |fetcher|
      %w[1 2 3 4].each do |version|
        fetcher.spec "a", version do |s|
          s.add_dependency "b", ">= 1"
        end
      end
      fetcher.spec "b", 1
      fetcher.spec "b", 2
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new

    assert_equal %w[a-4 b-2], res.resolve.map(&:full_name).sort
    assert_equal %w[a-4 b-2], fetched_gemspecs
  end

  def test_resolve_index_set_skips_version_with_unmet_ruby_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.spec "a", 2
      fetcher.spec "a", 3 do |s|
        s.required_ruby_version = ">= 999.0"
      end
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new

    assert_equal %w[a-2], res.resolve.map(&:full_name)
    assert_equal %w[a-2 a-3], fetched_gemspecs
  end

  def test_resolve_index_set_skips_dependency_version_with_unmet_rubygems_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.add_dependency "b", ">= 1"
      end
      fetcher.spec "b", 1
      fetcher.spec "b", 2 do |s|
        s.required_rubygems_version = ">= 999.0"
      end
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new

    assert_equal %w[a-1 b-1], res.resolve.map(&:full_name).sort
  end

  def test_resolve_index_set_names_ruby_requirement_when_no_version_fits
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.required_ruby_version = ">= 999.0"
      end
    end

    res = Gem::Resolver.new [make_dep("a", "= 1")], Gem::Resolver::IndexSet.new

    e = assert_raise Gem::DependencyResolutionError do
      res.resolve
    end

    assert_match(/requires Ruby >= 999.0/, e.message)
  end

  def test_resolve_index_set_soft_missing_keeps_version_with_unmet_ruby_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1
      fetcher.spec "a", 2 do |s|
        s.required_ruby_version = ">= 999.0"
      end
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new
    res.soft_missing = true

    assert_equal %w[a-2], res.resolve.map(&:full_name)
  end

  def test_resolve_index_set_falls_back_to_variant_of_same_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.add_dependency "b", ">= 1"
      end
      fetcher.spec "b", 1
      fetcher.spec "b", 2
      fetcher.spec "b", 2 do |s|
        s.platform = Gem::Platform.local
        s.required_ruby_version = ">= 999.0"
        s.add_dependency "c", ">= 1"
      end
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new

    assert_equal %w[a-1 b-2], res.resolve.map(&:full_name).sort
  end

  def test_resolve_index_set_names_ruby_requirement_of_dependency
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.add_dependency "b", "= 2"
      end
      fetcher.spec "b", 2 do |s|
        s.required_ruby_version = ">= 999.0"
        s.add_dependency "c", ">= 5"
      end
      fetcher.spec "c", 1
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new

    e = assert_raise Gem::DependencyResolutionError do
      res.resolve
    end

    assert_match(/b 2 requires Ruby >= 999.0/, e.message)
  end

  def test_resolve_index_set_prerelease_when_stable_version_has_unmet_ruby_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.add_dependency "b", ">= 2"
      end
      fetcher.spec "b", 1 do |s|
        s.required_ruby_version = ">= 999.0"
      end
      fetcher.spec "b", "3.pre"
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new

    assert_equal %w[a-1 b-3.pre], res.resolve.map(&:full_name).sort
  end

  def test_deferred_metadata_excludes_local_gems
    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new
    version = Gem::Version.new 1
    local = Gem::Resolver::IndexSpecification.new nil, "a", version, Gem::Source::Local.new, "ruby"
    remote = Gem::Resolver::IndexSpecification.new nil, "a", version, Gem::Source.new(@gem_repo), "ruby"

    refute res.send(:deferred_metadata?, local)
    assert res.send(:deferred_metadata?, remote)
  end

  def test_no_overlap_specifically
    a = util_spec "a", "1"
    b = util_spec "b", "1"

    ad = make_dep "a", "= 1"
    bd = make_dep "b", "= 1"

    deps = [ad, bd]

    s = set(a, b)

    res = Gem::Resolver.new(deps, s)

    assert_resolves_to [a, b], res
  end

  def test_pulls_in_dependencies
    a = util_spec "a", "1"
    b = util_spec "b", "1", "c" => "= 1"
    c = util_spec "c", "1"

    ad = make_dep "a", "= 1"
    bd = make_dep "b", "= 1"

    deps = [ad, bd]

    s = set(a, b, c)

    res = Gem::Resolver.new(deps, s)

    assert_resolves_to [a, b, c], res
  end

  def test_picks_highest_version
    a1 = util_spec "a", "1"
    a2 = util_spec "a", "2"

    s = set(a1, a2)

    ad = make_dep "a"

    res = Gem::Resolver.new([ad], s)

    assert_resolves_to [a2], res
  end

  def test_picks_best_platform
    is      = Gem::Resolver::IndexSpecification
    unknown = Gem::Platform.new "unknown"

    spec_fetcher do |fetcher|
      fetcher.spec "a", 2

      fetcher.spec "a", 2 do |s|
        s.platform = Gem::Platform.local
      end

      fetcher.spec "a", 3 do |s|
        s.platform = unknown
      end
    end

    v2 = v(2)
    v3 = v(3)
    source = Gem::Source.new @gem_repo

    s = set

    a2    = is.new s, "a", v2, source, Gem::Platform::RUBY
    a2_p1 = is.new s, "a", v2, source, Gem::Platform.local.to_s
    a3_p2 = is.new s, "a", v3, source, unknown

    s.add a3_p2
    s.add a2_p1
    s.add a2

    ad = make_dep "a"

    res = Gem::Resolver.new([ad], s)

    assert_resolves_to [a2_p1.spec], res
  end

  def test_prefers_content_addressed_gem_for_same_platform
    ca_spec = util_spec "a", "1"
    spec = util_spec "a", "1"

    ca_spec.platform = Gem::Platform.local
    ca_spec.content_address = "abc1234567"
    spec.platform = Gem::Platform.local

    s = set(spec, ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [ca_spec], resolver
  end

  def test_locked_gem_uses_content_addressed_build_from_the_locked_source
    util_set_arch "x86_64-linux"
    util_pin_ruby_to_abi Gem.ruby_abi

    {
      %w[https://rubygems.org/ https://index.rubygems.org/] => "abc1234567",
      %w[https://gems.example/private https://user:pass@gems.example/private/] => "abc1234567",
      %w[https://gems.example/private/ https://gems.example/public/] => nil,
      %w[https://gems.example/ https://rubygems.org/] => nil,
    }.each do |(locked_uri, uri), content_address|
      ca_spec = util_ca_spec "a", 1, "abc1234567", ruby_abi: Gem.ruby_abi

      lock_set = Gem::Resolver::LockSet.new [Gem::Source.new(locked_uri)]
      lock_set.add "a", "1", Gem::Platform.new("x86_64-linux")

      remote_set = StaticSet.new [Gem::Resolver::SpecSpecification.new(nil, ca_spec, Gem::Source.new(uri))]

      resolver = Gem::Resolver.new [make_dep("a")], Gem::Resolver.compose_sets(lock_set, remote_set)
      resolver.locked_sets = [lock_set]

      actual = resolver.resolve.first.spec.content_address

      if content_address
        assert_equal content_address, actual, "#{uri} for #{locked_uri}"
      else
        assert_nil actual, "#{uri} for #{locked_uri}"
      end
    end
  ensure
    util_restore_RUBY_VERSION
  end

  def test_prefers_compatible_content_addressed_gem_over_more_specific_platform
    util_set_arch "arm64-darwin-27"
    current_abi = Gem.ruby_abi
    util_pin_ruby_to_abi current_abi

    ca_spec = util_spec "a", "1"
    fat_spec = util_spec "a", "1"

    ca_spec.platform = "arm64-darwin"
    ca_spec.required_ruby_version = "~> #{current_abi}.0"
    ca_spec.content_address = "abc1234567"
    fat_spec.platform = "arm64-darwin-27"

    s = set(fat_spec, ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [ca_spec], resolver
  ensure
    util_restore_RUBY_VERSION
  end

  def test_prefers_more_specific_platform_over_content_addressed_gem_for_another_ruby
    util_set_arch "arm64-darwin-27"

    ca_spec = util_spec "a", "1"
    fat_spec = util_spec "a", "1"

    ca_spec.platform = "arm64-darwin"
    ca_spec.required_ruby_version = ">= 999"
    ca_spec.content_address = "abc1234567"
    fat_spec.platform = "arm64-darwin-27"

    s = set(fat_spec, ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [fat_spec], resolver
  end

  def test_falls_back_to_non_content_addressable_when_content_addressed_gem_requires_other_rubygems_version
    ca_spec = util_spec "a", "1"
    non_content_addressable_spec = util_spec "a", "1"

    ca_spec.platform = Gem::Platform.local
    ca_spec.content_address = "abc1234567"
    ca_spec.required_rubygems_version = ">= 999"
    non_content_addressable_spec.platform = Gem::Platform.local

    s = set(non_content_addressable_spec, ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [non_content_addressable_spec], resolver
  end

  def test_falls_back_to_source_when_content_addressed_gem_requires_other_ruby
    ca_spec = util_spec "a", "1"
    source_spec = util_spec "a", "1"

    ca_spec.platform = Gem::Platform.local
    ca_spec.content_address = "abc1234567"
    ca_spec.required_ruby_version = ">= 999"
    source_spec.platform = Gem::Platform::RUBY

    s = set(source_spec, ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [source_spec], resolver
  end

  def test_falls_back_to_non_content_addressable_before_source_when_content_addressed_gem_requires_other_ruby
    ca_spec = util_spec "a", "1"
    non_content_addressable_spec = util_spec "a", "1"
    source_spec = util_spec "a", "1"

    ca_spec.platform = Gem::Platform.local
    ca_spec.content_address = "abc1234567"
    ca_spec.required_ruby_version = ">= 999"
    non_content_addressable_spec.platform = Gem::Platform.local
    source_spec.platform = Gem::Platform::RUBY

    s = set(source_spec, non_content_addressable_spec, ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [non_content_addressable_spec], resolver
  end

  def test_prefers_compatible_content_addressed_gem_when_multiple_abis_available
    current_abi = Gem.ruby_abi
    util_pin_ruby_to_abi current_abi

    ca_compatible = util_spec "a", "1"
    ca_incompatible = util_spec "a", "1"

    ca_compatible.platform = Gem::Platform.local
    ca_compatible.content_address = "abc1234567"
    ca_compatible.required_ruby_version = "~> #{current_abi}.0"
    ca_incompatible.platform = Gem::Platform.local
    ca_incompatible.content_address = "def1234567"
    ca_incompatible.required_ruby_version = "~> 999.0.0"

    s = set(ca_incompatible, ca_compatible)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)
    assert_resolves_to [ca_compatible], resolver
  ensure
    util_restore_RUBY_VERSION
  end

  def test_raises_when_only_content_addressed_gem_is_incompatible
    ca_spec = util_spec "a", "1"

    ca_spec.platform = Gem::Platform.local
    ca_spec.content_address = "abc1234567"
    ca_spec.required_ruby_version = "~> 999.0.0"

    s = set(ca_spec)
    dependency = make_dep "a"
    resolver = Gem::Resolver.new([dependency], s)

    assert_raise Gem::DependencyResolutionError do
      resolver.resolve
    end
  end

  def test_does_not_pick_musl_variants_on_non_musl_linux
    util_set_arch "aarch64-linux" do
      is = Gem::Resolver::IndexSpecification

      linux_musl = Gem::Platform.new("aarch64-linux-musl")

      spec_fetcher do |fetcher|
        fetcher.spec "libv8-node", "15.14.0.1" do |s|
          s.platform = Gem::Platform.local
        end

        fetcher.spec "libv8-node", "15.14.0.1" do |s|
          s.platform = linux_musl
        end
      end

      v15 = v("15.14.0.1")
      source = Gem::Source.new @gem_repo

      s = set

      v15_linux = is.new s, "libv8-node", v15, source, Gem::Platform.local.to_s
      v15_linux_musl = is.new s, "libv8-node", v15, source, linux_musl.to_s

      s.add v15_linux
      s.add v15_linux_musl

      ad = make_dep "libv8-node", "= 15.14.0.1"

      res = Gem::Resolver.new([ad], s)

      assert_resolves_to [v15_linux.spec], res
    end
  end

  def test_pick_generic_linux_variants_on_musl_linux
    util_set_arch "aarch64-linux-musl" do
      is = Gem::Resolver::IndexSpecification

      linux = Gem::Platform.new("aarch64-linux")

      spec_fetcher do |fetcher|
        fetcher.spec "libv8-node", "15.14.0.1" do |s|
          s.platform = linux
        end

        fetcher.spec "libv8-node", "15.14.0.1"
      end

      v15 = v("15.14.0.1")
      source = Gem::Source.new @gem_repo

      s = set

      v15_ruby = is.new s, "libv8-node", v15, source, Gem::Platform::RUBY
      v15_linux = is.new s, "libv8-node", v15, source, linux.to_s

      s.add v15_linux
      s.add v15_ruby

      ad = make_dep "libv8-node", "= 15.14.0.1"

      res = Gem::Resolver.new([ad], s)

      assert_resolves_to [v15_linux.spec], res
    end
  end

  def test_only_returns_spec_once
    a1 = util_spec "a", "1", "c" => "= 1"
    b1 = util_spec "b", "1", "c" => "= 1"

    c1 = util_spec "c", "1"

    ad = make_dep "a"
    bd = make_dep "b"

    s = set(a1, b1, c1)

    res = Gem::Resolver.new([ad, bd], s)

    assert_resolves_to [a1, b1, c1], res
  end

  def test_picks_lower_version_when_needed
    a1 = util_spec "a", "1", "c" => ">= 1"
    b1 = util_spec "b", "1", "c" => "= 1"

    c1 = util_spec "c", "1"
    c2 = util_spec "c", "2"

    ad = make_dep "a"
    bd = make_dep "b"

    s = set(a1, b1, c1, c2)

    res = Gem::Resolver.new([ad, bd], s)

    assert_resolves_to [a1, b1, c1], res
  end

  def test_conflict_resolution_only_effects_correct_spec
    a1 = util_spec "a", "1", "c" => ">= 1"
    b1 = util_spec "b", "1", "d" => ">= 1"

    d3 = util_spec "d", "3", "c" => "= 1"
    d4 = util_spec "d", "4", "c" => "= 1"

    c1 = util_spec "c", "1"
    c2 = util_spec "c", "2"

    ad = make_dep "a"
    bd = make_dep "b"

    s = set(a1, b1, d3, d4, c1, c2)

    res = Gem::Resolver.new([ad, bd], s)

    assert_resolves_to [a1, b1, c1, d4], res
  end

  def test_backoff_higher_version_to_satisfy_dep
    t3 = util_spec "railties", "3.2"
    t4 = util_spec "railties", "4.0"

    r3 = util_spec "rails", "3.2", "railties" => "= 3.2"
    r4 = util_spec "rails", "4.0", "railties" => "= 4.0"

    rd = make_dep "rails", "3.2"

    c3 = util_spec "coffee", "3.0", "railties" => "~> 3.0"
    c4 = util_spec "coffee", "4.0", "railties" => "~> 4.0"

    cd = make_dep "coffee"

    s = set(t3, t4, r3, r4, c3, c4)

    res = Gem::Resolver.new([rd, cd], s)

    assert_resolves_to [r3, t3, c3], res
  end

  def test_raises_dependency_error
    a1 = util_spec "a", "1", "c" => "= 1"
    b1 = util_spec "b", "1", "c" => "= 2"

    c1 = util_spec "c", "1"
    c2 = util_spec "c", "2"

    ad = make_dep "a"
    bd = make_dep "b"

    s = set(a1, b1, c1, c2)

    r = Gem::Resolver.new([ad, bd], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_nil e.conflict
    assert_match(/your request/, e.message)
    assert_match(/a depends on c/, e.message)
    assert_match(/b depends on c/, e.message)
  end

  def test_raises_when_a_gem_is_missing
    ad = make_dep "a"

    r = Gem::Resolver.new([ad], set)

    e = assert_raise Gem::UnsatisfiableDependencyError do
      r.resolve
    end

    assert_equal "Unable to resolve dependency: user requested 'a (>= 0)'",
                 e.message

    assert_equal "a (>= 0)", e.dependency.to_s
  end

  def test_raises_when_a_gem_version_is_missing
    a1 = util_spec "a", "1"

    ad = make_dep "a", "= 3"

    r = Gem::Resolver.new([ad], set(a1))

    e = assert_raise Gem::UnsatisfiableDependencyError do
      r.resolve
    end

    assert_equal "a (= 3)", e.dependency.to_s
  end

  def test_raises_and_reports_a_toplevel_request_properly
    a1 = util_spec "a", "1"
    ad = make_dep "a", "= 3"

    r = Gem::Resolver.new([ad], set(a1))

    e = assert_raise Gem::UnsatisfiableDependencyError do
      r.resolve
    end

    assert_equal "Unable to resolve dependency: user requested 'a (= 3)'",
                 e.message
  end

  def test_raises_and_reports_an_implicit_request_properly
    a1 = util_spec "a", "1" do |s|
      s.add_dependency "b", "= 2"
    end

    ad = make_dep "a", "= 1"

    r = Gem::Resolver.new([ad], set(a1))

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/depends on b = 2 which could not be found in any repository/, e.message)
  end

  def test_raises_when_possibles_are_exhausted
    a1 = util_spec "a", "1", "c" => ">= 2"
    b1 = util_spec "b", "1", "c" => "= 1"

    c1 = util_spec "c", "1"
    c2 = util_spec "c", "2"
    c3 = util_spec "c", "3"

    s = set(a1, b1, c1, c2, c3)

    ad = make_dep "a"
    bd = make_dep "b"

    r = Gem::Resolver.new([ad, bd], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_nil e.conflict
    assert_match(/a depends on c/, e.message)
    assert_match(/b depends on c/, e.message)
  end

  def test_keeps_resolving_after_seeing_satisfied_dep
    a1 = util_spec "a", "1", "b" => "= 1", "c" => "= 1"
    b1 = util_spec "b", "1"
    c1 = util_spec "c", "1"

    ad = make_dep "a"
    bd = make_dep "b"

    s = set(a1, b1, c1)

    r = Gem::Resolver.new([ad, bd], s)

    assert_resolves_to [a1, b1, c1], r
  end

  def test_common_rack_activation_scenario
    rack100 = util_spec "rack", "1.0.0"
    rack101 = util_spec "rack", "1.0.1"

    lib1 =    util_spec "lib", "1", "rack" => ">= 1.0.1"

    rails =   util_spec "rails", "3", "actionpack" => "= 3"
    ap =      util_spec "actionpack", "3", "rack" => ">= 1.0.0"

    d1 = make_dep "rails"
    d2 = make_dep "lib"

    s = set(lib1, rails, ap, rack100, rack101)

    r = Gem::Resolver.new([d1, d2], s)

    assert_resolves_to [rails, ap, rack101, lib1], r

    # check it with the deps reverse too

    r = Gem::Resolver.new([d2, d1], s)

    assert_resolves_to [lib1, rack101, rails, ap], r
  end

  def test_backtracks_to_the_first_conflict
    a1 = util_spec "a", "1"
    a2 = util_spec "a", "2"
    a3 = util_spec "a", "3"
    a4 = util_spec "a", "4"

    d1 = make_dep "a"
    d2 = make_dep "a", ">= 2"
    d3 = make_dep "a", "= 1"

    s = set(a1, a2, a3, a4)

    r = Gem::Resolver.new([d1, d2, d3], s)

    assert_raise Gem::DependencyResolutionError do
      r.resolve
    end
  end

  def test_resolve_conflict
    a1 = util_spec "a", 1
    a2 = util_spec "a", 2

    b2 = util_spec "b", 2, "a" => "~> 2.0"

    s = set a1, a2, b2

    a_dep = dep "a", "~> 1.0"
    b_dep = dep "b"

    r = Gem::Resolver.new [a_dep, b_dep], s

    assert_raise Gem::DependencyResolutionError do
      r.resolve
    end
  end

  def test_resolve_bug_699
    a1 = util_spec "a", "1", "b" => "= 2",
                             "c" => "~> 1.0.3"

    b1 = util_spec "b", "2", "c" => "~> 1.0"

    c1 = util_spec "c", "1.0.9"
    c2 = util_spec "c", "1.1.0"
    c3 = util_spec "c", "1.2.0"

    s = set a1, b1, c1, c2, c3

    a_dep = dep "a", "= 1"

    r = Gem::Resolver.new [a_dep], s

    assert_resolves_to [a1, b1, c1], r
  end

  def test_resolve_rollback
    a1 = util_spec "a", 1
    a2 = util_spec "a", 2

    b1 = util_spec "b", 1, "a" => "~> 1.0"
    b2 = util_spec "b", 2, "a" => "~> 2.0"

    s = set a1, a2, b1, b2

    a_dep = dep "a", "~> 1.0"
    b_dep = dep "b"

    r = Gem::Resolver.new [a_dep, b_dep], s

    assert_resolves_to [a1, b1], r
  end

  # actionmailer 2.3.4
  # activemerchant 1.5.0
  # activesupport 2.3.5, 2.3.4
  # Activemerchant needs activesupport >= 2.3.2. When you require activemerchant, it will activate the latest version that meets that requirement which is 2.3.5. Actionmailer on the other hand needs activesupport = 2.3.4. When rubygems tries to activate activesupport 2.3.4, it will raise an error.

  def test_simple_activesupport_problem
    sup1  = util_spec "activesupport", "2.3.4"
    sup2  = util_spec "activesupport", "2.3.5"

    merch = util_spec "activemerchant", "1.5.0", "activesupport" => ">= 2.3.2"
    mail =  util_spec "actionmailer", "2.3.4", "activesupport" => "= 2.3.4"

    s = set(mail, merch, sup1, sup2)

    d1 = make_dep "activemerchant"
    d2 = make_dep "actionmailer"

    r = Gem::Resolver.new([d1, d2], s)

    assert_resolves_to [merch, mail, sup1], r
  end

  def test_second_level_backout
    b1 = util_spec "b", "1", { "c" => ">= 1" }, "lib/b.rb"
    b2 = util_spec "b", "2", { "c" => ">= 2" }, "lib/b.rb"
    c1 = util_spec "c", "1"
    c2 = util_spec "c", "2"
    d1 = util_spec "d", "1", { "c" => "< 2" },  "lib/d.rb"
    d2 = util_spec "d", "2", { "c" => "< 2" },  "lib/d.rb"

    s = set(b1, b2, c1, c2, d1, d2)

    p1 = make_dep "b", "> 0"
    p2 = make_dep "d", "> 0"

    r = Gem::Resolver.new([p1, p2], s)

    assert_resolves_to [b1, c1, d2], r
  end

  def test_picks_highest_version_across_sources
    source_a = Gem::Source.new "http://example.com/a"
    source_b = Gem::Source.new "http://example.com/b"
    source_c = Gem::Source.new "http://example.com/c"

    spec_a_1 = util_spec "some-dep", "0.0.1"
    spec_a_2 = util_spec "some-dep", "1.0.0"
    spec_b_1 = util_spec "some-dep", "0.0.1"
    spec_b_2 = util_spec "some-dep", "0.0.2"
    spec_c_1 = util_spec "some-dep", "0.1.0"

    set = StaticSet.new [
      Gem::Resolver::SpecSpecification.new(nil, spec_b_1, source_b),
      Gem::Resolver::SpecSpecification.new(nil, spec_b_2, source_b),
      Gem::Resolver::SpecSpecification.new(nil, spec_c_1, source_c),
      Gem::Resolver::SpecSpecification.new(nil, spec_a_2, source_a),
      Gem::Resolver::SpecSpecification.new(nil, spec_a_1, source_a),
    ]

    dependency = make_dep "some-dep", "> 0"

    resolver = Gem::Resolver.new [dependency], set

    assert_resolves_to [spec_a_2], resolver
  end

  def test_same_version_prefers_earlier_source
    source_a = Gem::Source.new "http://example.com/a"
    source_b = Gem::Source.new "http://example.com/b"

    spec_a = util_spec "some-dep", "1.0.0"
    spec_b = util_spec "some-dep", "1.0.0"

    set = StaticSet.new [
      Gem::Resolver::SpecSpecification.new(nil, spec_a, source_a),
      Gem::Resolver::SpecSpecification.new(nil, spec_b, source_b),
    ]

    resolver = Gem::Resolver.new [make_dep("some-dep", "> 0")], set
    result = resolver.resolve

    assert_equal source_a, result.first.spec.source
  end

  def test_same_version_prefers_earlier_source_when_order_flipped
    source_a = Gem::Source.new "http://example.com/a"
    source_b = Gem::Source.new "http://example.com/b"

    spec_a = util_spec "some-dep", "1.0.0"
    spec_b = util_spec "some-dep", "1.0.0"

    set = StaticSet.new [
      Gem::Resolver::SpecSpecification.new(nil, spec_b, source_b),
      Gem::Resolver::SpecSpecification.new(nil, spec_a, source_a),
    ]

    resolver = Gem::Resolver.new [make_dep("some-dep", "> 0")], set
    result = resolver.resolve

    assert_equal source_b, result.first.spec.source
  end

  def test_select_local_platforms
    r = Gem::Resolver.new nil, nil

    a1 = util_spec "a", 1

    a1_p1 = util_spec "a", 1 do |s|
      s.platform = Gem::Platform.local
    end

    a1_p2 = util_spec "a", 1 do |s|
      s.platform = "unknown"
    end

    selected = r.select_local_platforms [a1, a1_p1, a1_p2]

    assert_equal [a1, a1_p1], selected
  end

  def test_search_for_local_platform_partial_string_match
    a1 = util_spec "a", 1

    a1_p1 = util_spec "a", 1 do |s|
      s.platform = Gem::Platform.local.os
    end

    a1_p2 = util_spec "a", 1 do |s|
      s.platform = "unknown"
    end

    s = set(a1_p1, a1_p2, a1)
    d = [make_dep("a")]
    r = Gem::Resolver.new(d, s)

    assert_resolves_to [a1_p1], r
  end

  def test_raises_and_explains_when_platform_prevents_install
    a1 = util_spec "a", "1" do |s|
      s.platform = Gem::Platform.new %w[c p 1]
    end

    ad = make_dep "a", "= 1"

    r = Gem::Resolver.new([ad], set(a1))

    e = assert_raise Gem::UnsatisfiableDependencyError do
      r.resolve
    end

    assert_match "No match for 'a (= 1)' on this platform. Found: c-p-1",
                 e.message
  end

  def test_resolve_prerelease_not_considered_when_stable_exists
    # a-1.0 depends on b ~> 2.0 - only b-2.0.pre satisfies that, but
    # b also has a stable version (1.0), so prereleases are filtered out.
    # The resolver must fail, not silently use b-2.0.pre during propagation.
    a_stable = util_spec "a", "1.0" do |s|
      s.add_dependency "b", "~> 2.0"
    end

    b_stable = util_spec "b", "1.0"
    b_pre = util_spec "b", "2.0.pre"

    s = set(a_stable, b_stable, b_pre)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    assert_raise Gem::DependencyResolutionError do
      r.resolve
    end
  end

  def test_resolve_prerelease_considered_when_enabled
    a_stable = util_spec "a", "1.0" do |s|
      s.add_dependency "b", ">= 1.0"
    end

    b_pre = util_spec "b", "2.0.pre"

    s = set(a_stable, b_pre)
    s.prerelease = true

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    assert_resolves_to [a_stable, b_pre], r
  end

  def test_resolve_prerelease_used_when_no_stable_versions_exist
    a_stable = util_spec "a", "1.0" do |s|
      s.add_dependency "b", ">= 1.0"
    end

    b_pre = util_spec "b", "2.0.pre"
    b_other_pre = util_spec "b", "1.0.pre"

    s = set(a_stable, b_pre, b_other_pre)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    assert_resolves_to [a_stable, b_pre], r
  end

  def test_resolve_prerelease_used_when_no_stable_versions_exist_with_soft_missing
    a_stable = util_spec "a", "1.0" do |s|
      s.add_dependency "b", "~> 3.1"
    end

    b_pre = util_spec "b", "3.1.9.dev"

    s = set(a_stable, b_pre)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)
    r.soft_missing = true

    assert_resolves_to [a_stable, b_pre], r
  end

  def test_resolve_prerelease_not_considered_when_stable_exists_with_soft_missing
    a_stable = util_spec "a", "1.0" do |s|
      s.add_dependency "b", ">= 1.0"
    end

    b_stable = util_spec "b", "1.0"
    b_pre = util_spec "b", "2.0.pre"

    s = set(a_stable, b_stable, b_pre)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)
    r.soft_missing = true

    assert_resolves_to [a_stable, b_stable], r
  end

  def test_resolve_index_set_soft_missing_prefers_stable_version_with_unmet_ruby_version
    spec_fetcher do |fetcher|
      fetcher.spec "a", 1 do |s|
        s.add_dependency "b", ">= 1"
      end
      fetcher.spec "b", 1 do |s|
        s.required_ruby_version = ">= 999.0"
      end
      fetcher.spec "b", "3.pre"
    end

    res = Gem::Resolver.new [make_dep("a")], Gem::Resolver::IndexSet.new
    res.soft_missing = true

    assert_equal %w[a-1 b-1], res.resolve.map(&:full_name).sort
  end

  def test_resolve_prerelease_required_by_exact_requirement
    # A root dep with an exact prerelease version must resolve to that
    # version even when stable versions of the same gem are in the set.
    # Gem.finish_resolve hits this: it imports loaded_specs as exact-version
    # deps, so the currently-activated prerelease bundler becomes a root dep.
    a_stable = util_spec "a", "1.0"
    a_pre = util_spec "a", "2.0.pre"

    s = set(a_stable, a_pre)

    ad = make_dep "a", "= 2.0.pre"
    r = Gem::Resolver.new([ad], s)

    assert_resolves_to [a_pre], r
  end

  def test_resolve_transitive_prerelease_required_by_exact_requirement
    # A transitive dep with an exact prerelease version must resolve to that
    # version even when stable versions of the same gem are in the set.
    # The gate on prereleases lives in versions_for and is per-constraint:
    # `= 2.0.pre` carries a prerelease bound, so prereleases are admitted for
    # this range even though the global prerelease flag is off.
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "b", "= 2.0.pre"
    end

    b_stable = util_spec "b", "1.0"
    b_pre = util_spec "b", "2.0.pre"

    s = set(a, b_stable, b_pre)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    assert_resolves_to [a, b_pre], r
  end

  def test_error_includes_platform_hint_when_specs_exist_for_other_platforms
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "b", ">= 1.0"
    end

    b_foreign = util_spec "b", "1.0" do |s|
      s.platform = "java"
    end

    s = set(a, b_foreign)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/could not be found in any repository/, e.message)
    assert_match(/b-1.0-java/, e.message)
  end

  def test_error_includes_ruby_version_hint_when_filtered
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "b", ">= 1.0"
    end

    b = util_spec "b", "1.0" do |s|
      s.required_ruby_version = ">= 999.0"
    end

    s = set(a, b)

    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/requires Ruby/, e.message)
    assert_match(/you have/, e.message)
  end

  def test_root_gem_incompatible_ruby_version_names_ruby_requirement
    # A requested (root) gem available only for an incompatible Ruby version
    # flows through the solver to a DependencyResolutionError whose message
    # names the Ruby requirement. This matches Bundler (which models Ruby as a
    # synthetic dependency and reports a solve failure) and is clearer than the
    # platform-oriented UnsatisfiableDependencyError. Contrast the foreign-
    # *platform* case (test_raises_and_explains_when_platform_prevents_install),
    # which is genuinely "not found" and does raise UnsatisfiableDependencyError.
    a = util_spec "a", "1.0" do |s|
      s.required_ruby_version = ">= 999.0"
    end

    ad = make_dep "a", "= 1.0"
    r = Gem::Resolver.new([ad], set(a))

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/requires Ruby >= 999.0/, e.message)
  end

  def test_self_dependency_does_not_crash
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "a"
    end

    s = set(a)
    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    assert_resolves_to [a], r
  end

  def test_contradictory_root_requirements_give_clear_error
    a1 = util_spec "a", "1"
    a2 = util_spec "a", "2"

    s = set(a1, a2)
    r = Gem::Resolver.new([make_dep("a", "= 1"), make_dep("a", "= 2")], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/contradictory/, e.message)
    refute_match(/unknown package/, e.message)
  end

  def test_empty_range_transitive_dep_does_not_say_unknown
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "b", "> 2", "< 1"
    end

    b = util_spec "b", "1.5"

    s = set(a, b)
    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/contradictory/, e.message)
    refute_match(/unknown package/, e.message)
  end

  def test_error_hints_about_prerelease_when_filtered
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "b", "~> 2.0"
    end

    b_stable = util_spec "b", "1.0"
    b_pre = util_spec "b", "2.0.pre"

    s = set(a, b_stable, b_pre)
    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/pre-release/, e.message)
    assert_match(/--prerelease/, e.message)
  end

  def test_soft_missing_skips_dep_with_wrong_version
    a = util_spec "a", "1.0" do |s|
      s.add_dependency "b", ">= 2.0"
    end

    b = util_spec "b", "1.0"

    s = set(a, b)
    ad = make_dep "a"
    r = Gem::Resolver.new([ad], s)
    r.soft_missing = true

    # b exists but only 1.0, which doesn't satisfy >= 2.0.
    # With soft_missing (--force), the dep should be skipped.
    assert_resolves_to [a], r
  end

  def test_backtracks_to_clean_sibling_when_higher_version_has_missing_dep
    a1 = util_spec "a", "1"
    a2 = util_spec "a", "2" do |s|
      s.add_dependency "zzz", ">= 1"
    end

    r = Gem::Resolver.new([make_dep("a")], set(a1, a2))

    # 'zzz' has zero specs anywhere, so a-2 is unusable, but a-1 is clean
    # and resolution must backtrack to it rather than declaring every
    # version of 'a' invalid.
    assert_resolves_to [a1], r
  end

  def test_backtracks_when_all_versions_of_a_dependency_conflict
    aa1 = util_spec "aa", "1.0.0"
    aa2 = util_spec "aa", "2.0.0", "ff" => nil, "ll" => nil
    ff1 = util_spec "ff", "1.0.0", "ll" => "< 1"
    ff2 = util_spec "ff", "2.0.0", "ll" => "= 3"
    ll = util_spec "ll", "2.0.0"

    resolver = Gem::Resolver.new([make_dep("aa")], set(aa1, aa2, ff1, ff2, ll))

    assert_resolves_to [aa1], resolver
  end

  def test_backtracks_over_band_of_bad_high_versions_to_clean_lower
    a1 = util_spec "a", "1"
    a2 = util_spec "a", "2" do |s|
      s.add_dependency "zzz", ">= 1"
    end
    a3 = util_spec "a", "3" do |s|
      s.add_dependency "zzz", ">= 1"
    end

    r = Gem::Resolver.new([make_dep("a")], set(a1, a2, a3))

    # Only the a-2..a-3 band shares the missing 'zzz' dep and should be
    # eliminated; band scoping is load-bearing here, not just sibling
    # presence.
    assert_resolves_to [a1], r
  end

  def test_backtracks_when_one_of_several_deps_is_missing
    good = util_spec "good", "1"
    a1 = util_spec "a", "1" do |s|
      s.add_dependency "good", ">= 1"
    end
    a2 = util_spec "a", "2" do |s|
      s.add_dependency "good", ">= 1"
      s.add_dependency "zzz", ">= 1"
    end

    r = Gem::Resolver.new([make_dep("a")], set(a1, a2, good))

    # Only a-2, which carries the missing 'zzz' dep, is eliminated; the
    # per-dep check inside a multi-dep version must not poison a-1.
    assert_resolves_to [a1, good], r
  end

  def test_fails_when_every_version_depends_on_missing_package
    a1 = util_spec "a", "1" do |s|
      s.add_dependency "zzz", ">= 1"
    end
    a2 = util_spec "a", "2" do |s|
      s.add_dependency "zzz", ">= 1"
    end

    r = Gem::Resolver.new([make_dep("a")], set(a1, a2))

    e = assert_raise Gem::DependencyResolutionError do
      r.resolve
    end

    assert_match(/every version of a depends on zzz >= 1 which could not be found in any repository/, e.message)
  end

  def test_resolves_when_only_lowest_version_has_missing_dep
    a1 = util_spec "a", "1" do |s|
      s.add_dependency "zzz", ">= 1"
    end
    a2 = util_spec "a", "2"

    r = Gem::Resolver.new([make_dep("a")], set(a1, a2))

    # a-2 is preferred/tried first, so this is already green; it guards
    # against the bug being re-introduced in an order-sensitive way.
    assert_resolves_to [a2], r
  end

  def test_filtered_platform_dep_lets_clean_sibling_backtrack
    a1 = util_spec "a", "1"
    a2 = util_spec "a", "2" do |s|
      s.add_dependency "b", ">= 1.0"
    end
    b_java = util_spec "b", "1.0" do |s|
      s.platform = "java"
    end

    r = Gem::Resolver.new([make_dep("a")], set(a1, a2, b_java))

    # 'b' EXISTS in the unfiltered specs but is platform-filtered, so a-2
    # is unusable via NoVersions (not InvalidDependency). Resolution must
    # backtrack to the clean a-1 rather than eliminating it.
    assert_resolves_to [a1], r
  end
end
