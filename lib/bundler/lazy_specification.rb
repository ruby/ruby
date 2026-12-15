# frozen_string_literal: true

require_relative "force_platform"

module Bundler
  class LazySpecification
    include MatchMetadata
    include MatchPlatform
    include ForcePlatform

    attr_reader :name, :version, :platform, :materialization, :content_addresses
    attr_accessor :source, :remote, :force_ruby_platform, :dependencies, :required_ruby_version, :required_rubygems_version
    attr_accessor :overrides

    #
    # For backwards compatibility with existing lockfiles, if the most specific
    # locked platform is not a specific platform like x86_64-linux or
    # universal-java-11, then we keep the previous behaviour of resolving the
    # best platform variant at materiliazation time. For previous bundler
    # versions (before 2.2.0) this was always the case (except when the lockfile
    # only included non-ruby platforms), but we're also keeping this behaviour
    # on newer bundlers unless users generate the lockfile from scratch or
    # explicitly add a more specific platform.
    #
    attr_accessor :most_specific_locked_platform

    alias_method :runtime_dependencies, :dependencies

    def self.from_spec(s)
      content_addresses = if s.is_a?(LazySpecification)
        s.content_addresses
      elsif s.content_address
        { s.content_address => Gem::ContentAddress.ruby_abi_for(s.required_ruby_version) }
      else
        {}
      end
      lazy_spec = new(s.name, s.version, s.platform, s.source, content_addresses: content_addresses)
      lazy_spec.dependencies = s.runtime_dependencies
      lazy_spec.required_ruby_version = s.required_ruby_version
      lazy_spec.required_rubygems_version = s.required_rubygems_version
      lazy_spec.overrides = s.overrides if s.is_a?(LazySpecification)
      lazy_spec
    end

    def initialize(name, version, platform, source = nil, content_addresses: {}, **materialization_options)
      @name          = name
      @version       = version
      @dependencies  = []
      @required_ruby_version = Gem::Requirement.default
      @required_rubygems_version = Gem::Requirement.default
      @platform = platform || Gem::Platform::RUBY
      self.content_addresses = content_addresses

      @original_source = source
      @source = source
      @materialization_options = materialization_options

      @force_ruby_platform = default_force_ruby_platform
      @most_specific_locked_platform = nil
      @materialization = nil
    end

    def content_addresses=(addresses)
      @content_addresses = addresses.sort_by {|address, ruby_abi| [ruby_abi.to_s, address] }.to_h
    end

    def content_addressed_full_names
      @content_addresses.keys.map {|address| "#{@name}-#{@version}-#{address}" }
    end

    def missing?
      @materialization == self
    end

    def incomplete?
      @materialization.nil?
    end

    def source_changed?
      @original_source != source
    end

    def full_name
      @full_name ||= if platform == Gem::Platform::RUBY
        "#{@name}-#{@version}"
      else
        "#{@name}-#{@version}-#{platform}"
      end
    end

    def file_name
      "#{full_name}.gem"
    end

    def lock_name
      @lock_name ||= name_tuple.lock_name
    end

    def name_tuple
      Gem::NameTuple.new(@name, @version, @platform)
    end

    def ==(other)
      full_name == other.full_name
    end

    def eql?(other)
      full_name.eql?(other.full_name)
    end

    def hash
      full_name.hash
    end

    ##
    # Does this locked specification satisfy +dependency+?
    #
    # NOTE: Rubygems default requirement is ">= 0", which doesn't match
    # prereleases of 0 versions, like "0.0.0.dev" or "0.0.0.SNAPSHOT". However,
    # bundler users expect those to work. We need to make sure that Gemfile
    # dependencies without explicit requirements (which use ">= 0" under the
    # hood by default) are still valid for locked specs using this kind of
    # versions. The method implements an ad-hoc fix for that. A better solution
    # might be to change default rubygems requirement of dependencies to be ">=
    # 0.A" but that's a major refactoring likely to break things. Hopefully we
    # can attempt it in the future.
    #

    def satisfies?(dependency)
      return false unless @name == dependency.name

      effective_requirement = dependency.requirement == Gem::Requirement.default ? Gem::Requirement.new(">= 0.A") : dependency.requirement
      effective_requirement.satisfied_by?(Gem::Version.new(@version))
    end

    def to_lock
      out = String.new
      out << "    #{lock_name}\n"

      dependencies.sort_by(&:to_s).uniq.each do |dep|
        next if dep.type == :development
        out << "    #{dep.to_lock}\n"
      end

      out
    end

    # Every gem this row may install: the platform gem and each content-addressed
    # gem it lists, so a cache serves all the Rubies the lockfile covers.
    def materialize_for_cache
      source.remote!

      Array(materialize(self) {|specs| specs })
    end

    def materialized_for_installation(locked_platforms = nil)
      @materialization = materialize_for_installation(locked_platforms)

      self unless incomplete?
    end

    def materialize_for_installation(locked_platforms)
      source.local!

      if use_exact_resolved_specifications?
        spec = materialize(self, content_addressed_only: content_address_locked_for_running_ruby?) {|specs| choose_compatible(specs, fallback_to_non_installable: false) }
        return spec if spec

        # Exact spec is incompatible; in frozen mode, try to find a compatible platform variant
        # In non-frozen mode, return nil to trigger re-resolution and lockfile update
        if Bundler.frozen_bundle?
          materialize([name, version]) {|specs| resolve_best_platform(specs, locked_platforms: locked_platforms) }
        end
      else
        materialize([name, version]) {|specs| resolve_best_platform(specs) }
      end
    end

    def inspect
      "#<#{self.class} @name=\"#{name}\" (#{full_name.delete_prefix("#{name}-")})>"
    end

    def to_s
      lock_name
    end

    def git_version
      return unless source.is_a?(Bundler::Source::Git)
      " #{source.revision[0..6]}"
    end

    def force_ruby_platform!
      @force_ruby_platform = true
    end

    def replace_source_with!(gemfile_source)
      return unless gemfile_source.can_lock?(self)

      @source = gemfile_source

      true
    end

    private

    def use_exact_resolved_specifications?
      !source.is_a?(Source::Path) && ruby_platform_materializes_to_ruby_platform?
    end

    # Try platforms in order of preference until finding a compatible spec.
    # Used for legacy lockfiles and as a fallback when the exact locked spec
    # is incompatible. Falls back to frozen bundle behavior if none match.
    #
    # Restricting the candidate platforms is not enough to keep a frozen bundle
    # to the locked platforms, since a ruby gem is installable on any of them.
    def resolve_best_platform(specs, locked_platforms: nil)
      specs = MatchPlatform.select_all_content_address_match(specs, content_addresses)
      specs = specs.select {|spec| locked_platforms.include?(spec.platform) } if locked_platforms

      find_compatible_platform_spec(specs, locked_platforms: locked_platforms) || frozen_bundle_fallback(specs)
    end

    def find_compatible_platform_spec(specs, locked_platforms: nil)
      candidate_platforms(locked_platforms: locked_platforms).each do |plat|
        candidates = MatchPlatform.select_best_platform_match(specs, plat)
        spec = choose_compatible(candidates, fallback_to_non_installable: false, locked_platforms: locked_platforms)
        return spec if spec
      end
      nil
    end

    # Platforms to try in order of preference. Ruby platform is last since it
    # requires compilation, but works when precompiled gems are incompatible.
    # When a set of locked platforms is given (frozen mode), restrict the
    # candidates to those, so we never materialize a platform that wasn't locked.
    def candidate_platforms(locked_platforms: nil)
      target = source.is_a?(Source::Path) ? platform : Bundler.local_platform
      platforms = [target, platform, Gem::Platform::RUBY].uniq
      return platforms unless locked_platforms

      platforms & locked_platforms
    end

    # In frozen mode, accept any candidate. Will error at install time.
    # When target differs from locked platform, prefer locked platform's candidates
    # to preserve lockfile integrity.
    def frozen_bundle_fallback(specs)
      target = source.is_a?(Source::Path) ? platform : Bundler.local_platform
      fallback_platform = target == platform ? target : platform
      candidates = MatchPlatform.select_best_platform_match(specs, fallback_platform)
      choose_compatible(candidates)
    end

    def ruby_platform_materializes_to_ruby_platform?
      generic_platform = Bundler.generic_local_platform == Gem::Platform::JAVA ? Gem::Platform::JAVA : Gem::Platform::RUBY

      (most_specific_locked_platform != generic_platform) || force_ruby_platform || Bundler.settings[:force_ruby_platform]
    end

    # Once the lockfile pins the running Ruby's content-addressed gem, the
    # platform gem an earlier frozen fallback installed no longer satisfies the
    # row, so the pinned gem gets installed instead.
    def content_address_locked_for_running_ruby?
      Gem::ContentAddress.platform_eligible?(platform) && content_addresses.value?(Gem.ruby_abi)
    end

    def materialize(query, content_addressed_only: false)
      matching_specs = source.specs.search(query)
      matching_specs = matching_specs.select {|spec| Gem::ContentAddress.content_addressed?(spec, validate_ruby_abi: false) } if content_addressed_only
      return self if matching_specs.empty?

      yield matching_specs
    end

    # If in frozen mode, we fallback to a non-installable candidate because by
    # doing this we avoid re-resolving and potentially end up changing the
    # lockfile, which is not allowed. In that case, we will give a proper error
    # about the mismatch higher up the stack, right before trying to install the
    # bad gem.
    def choose_compatible(candidates, fallback_to_non_installable: Bundler.frozen_bundle?, locked_platforms: nil)
      override_list = overrides || []
      search = candidates.reverse.find do |spec|
        spec.is_a?(StubSpecification) || spec.matches_current_metadata_with_overrides?(override_list)
      end
      if search.nil? && fallback_to_non_installable
        search = candidates.last
      end

      if search
        validate_dependencies(search) if search.platform == platform

        if search.instance_of?(RemoteSpecification) || search.instance_of?(EndpointSpecification) ||
           (search.instance_of?(Gem::Specification) && search.source.is_a?(Source::Rubygems))
          # A frozen fallback onto a variant the lockfile locks too, like the
          # ruby gem, installs a locked gem rather than an insecure one.
          search.locked_platform = locked_platforms&.include?(search.platform) ? search.platform : platform
        end
      end
      search
    end

    # Validate dependencies of this locked spec are consistent with dependencies
    # of the actual spec that was materialized.
    #
    # Note that unless we are in strict mode (which we set during installation)
    # we don't validate dependencies of locally installed gems but
    # accept what's in the lockfile instead for performance, since loading
    # dependencies of locally installed gems would mean evaluating all gemspecs,
    # which would affect `bundler/setup` performance.
    def validate_dependencies(spec)
      if !@materialization_options[:strict] && spec.is_a?(StubSpecification)
        spec.dependencies = Override.rewrite_dependencies(overrides, name, dependencies)
      else
        if !source.is_a?(Source::Path) && spec.runtime_dependencies.sort != dependencies.sort
          raise IncorrectLockfileDependencies.new(self, spec.runtime_dependencies, dependencies)
        end
      end
    end
  end
end
