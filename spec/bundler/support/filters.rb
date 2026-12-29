# frozen_string_literal: true

require_relative "path"
require Spec::Path.rubygems_test_dir.join("pqc_utilities")

module Spec
  # Decides by the tags of an example whether it runs here.
  module Filters
    # Version-gated specs care about the RubyGems that spec-spawned processes
    # run, which under RGV=system is older than the one loaded in this process.
    RUBYGEMS_VERSION = Gem::Version.new(ENV["BUNDLER_SPEC_SYSTEM_RUBYGEMS_VERSION"] || Gem::VERSION)
    GIT_VERSION = Gem::Version.new(`git --version`[/(\d+\.\d+\.\d+)/, 1])

    # The tags that keep an example from running.
    EXCLUSIONS = {
      realworld: true,
      if: lambda(&:!),
      rubygems: ->(requirement) { !Gem::Requirement.new(requirement).satisfied_by?(RUBYGEMS_VERSION) },
      git: ->(requirement) { !Gem::Requirement.new(requirement).satisfied_by?(GIT_VERSION) },
      ruby_repo: !ENV["GEM_COMMAND"].nil?,
      no_color_tty: Gem.win_platform? || !ENV["GITHUB_ACTION"].nil?,
      permissions: Gem.win_platform?,
      readline: Gem.win_platform?,
      jruby_only: RUBY_ENGINE != "jruby",
      truffleruby_only: RUBY_ENGINE != "truffleruby",
      man: Gem.win_platform?,
      mri_only: RUBY_ENGINE != "ruby",
      ml_dsa: !Gem::PQCUtilities.support_ml_dsa_key_load?,
      no_ml_dsa: Gem::PQCUtilities.support_ml_dsa_key_load?,
    }.select {|_, rule| rule }.freeze

    @tags = []
    @lines = Hash.new {|lines, path| lines[path] = [] }

    class << self
      attr_reader :tags

      # Runs only the examples with one of the tags, even if it is an exclusion.
      def add_tag(tag)
        @tags << tag.to_sym
      end

      # Runs only the example or the group that the line is in.
      def add_line(path, line)
        @lines[File.exist?(path) ? File.realpath(path) : path] << line
      end

      def run?(example)
        metadata = example.metadata
        return false if @tags.any? && metadata.values_at(*@tags).none?
        return false if EXCLUSIONS.any? {|tag, rule| metadata.key?(tag) && !@tags.include?(tag) && excluded?(rule, metadata[tag]) }

        !@lines.key?(example.file) || @lines[example.file].any? {|line| at_line?(example, line) }
      end

      private

      def excluded?(rule, value)
        rule.respond_to?(:call) ? rule.call(value) : value
      end

      def at_line?(example, line)
        start = ExampleGroup::STARTS[example.file].select {|number| number <= line }.max
        example.locations.any? {|location| location.path == example.file && location.line == start }
      end
    end
  end
end
