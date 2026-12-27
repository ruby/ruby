# frozen_string_literal: true

require "digest"

module Spec
  # Locks a Gemfile through Bundler::Definition, without running a command,
  # building a gem or starting a fake server. The gems come from an index in
  # memory, see Spec::Builders#build_index.
  module Locking
    # Returns what a compact index server returns for the gems of an index.
    class IndexFetcher < Bundler::Fetcher
      def initialize(remote, index)
        super(remote)
        @index = index
      end

      def api_fetcher?
        true
      end

      private

      def fetch_specs(names)
        found = []
        names = names.dup

        while name = names.shift
          next if found.include?(name)

          found << name
          @index.search(name).each {|spec| names.concat(spec.runtime_dependencies.map(&:name)) }
        end

        found.flat_map {|gem_name| @index.search(gem_name) }.map do |spec|
          dependencies = spec.runtime_dependencies.map {|dep| [dep.name, dep.requirement.as_list] }
          metadata = {
            "ruby" => spec.required_ruby_version.as_list,
            "rubygems" => spec.required_rubygems_version.as_list,
            "checksum" => [Locking.checksum_digest_for(@index, spec.full_name)],
          }.merge(spec.metadata)

          [spec.name, spec.version.to_s, spec.platform.to_s, dependencies, metadata]
        end
      end
    end

    # The gems of an index have no package, so their checksum is made from the
    # full name. Raises when the index does not have the gem, so that a typo in an
    # expected CHECKSUMS section can't go unnoticed.
    def self.checksum_digest_for(index, full_name)
      raise ArgumentError, "#{full_name} is not in the index" unless index.any? {|spec| spec.full_name == full_name }

      Digest::SHA256.hexdigest(full_name)
    end

    # Returns the lockfile that `bundle lock` writes for the Gemfile.
    #
    # `index` holds the gems of every remote. `lockfile` is the lockfile to start
    # from, none by default, and `unlock` is what Bundler::Definition.build takes.
    # The block can change the definition before it is resolved.
    #
    # `materialize` also picks the specs to install, like `bundle install` and
    # `bundle update` do. That can resolve again and change the lockfile.
    def lock_definition(gemfile, index, lockfile: nil, unlock: {}, materialize: false)
      with_simulated_platform do
        without_env_side_effects do
          ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
          ENV["SKIP_BUNDLER_CHECKSUM"] = "true"
          Bundler.reset!

          lockfile ? bundled_app_lock.write(lockfile) : FileUtils.rm_f(bundled_app_lock)

          dsl = Bundler::Dsl.new
          dsl.eval_gemfile(bundled_app_gemfile, gemfile)
          definition = dsl.to_definition(bundled_app_lock, unlock)

          definition.sources.rubygems_sources.each do |source|
            fetchers = source.remotes.to_h do |uri|
              remote = Bundler::Source::Rubygems::Remote.new(uri, cooldown: source.cooldown_for(uri))
              [remote, IndexFetcher.new(remote, index)]
            end
            source.define_singleton_method(:remote_fetchers) { fetchers }
          end

          definition.remotely!
          yield definition if block_given?
          definition.specs if materialize
          definition.to_lock
        end
      ensure
        Bundler.reset!
      end
    end
  end
end
