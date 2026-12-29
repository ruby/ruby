# frozen_string_literal: true

require_relative "expect"
require_relative "the_bundle"

module Spec
  module Matchers
    class IncludeGems < Expect::Matcher
      def initialize(example, names, source: nil, groups: [], **options)
        super("include gems", names)
        @example = example
        @source = source
        @groups = Array(groups).map(&:inspect).join(", ")
        @options = options.merge(raise_on_error: false)
      end

      def matches?(actual)
        @actual = actual
        check_the_bundle
        @errors = @expected.filter_map do |full_name|
          name, version, platform = full_name.split(/\s+/)
          platform ||= "ruby"
          require_path = name.tr("-", "/")
          version_const = name == "bundler" ? "Bundler::VERSION" : Spec::Builders.constantize(name)
          source_const = "#{Spec::Builders.constantize(name)}_SOURCE"
          ruby <<~R
            require 'bundler'
            Bundler.setup(#{groups})

            require '#{require_path}'
            actual_version, actual_platform = #{version_const}.split(/\s+/, 2)
            actual_platform ||= "ruby"
            unless Gem::Version.new(actual_version) == Gem::Version.new('#{version}')
              puts actual_version
              exit 64
            end
            unless actual_platform.to_s == '#{platform}'
              puts actual_platform
              exit 65
            end
            require '#{require_path}/source'
            exit 0 if #{source.nil?}
            actual_source = #{source_const}
            unless actual_source == '#{source}'
              puts actual_source
              exit 66
            end
          R
          next if exitstatus == 0
          if exitstatus == 64
            actual_version = out.split("\n").last
            next "#{name} was expected to be at version #{version} but was #{actual_version}"
          end
          if exitstatus == 65
            actual_platform = out.split("\n").last
            next "#{name} was expected to be of platform #{platform} but was #{actual_platform}"
          end
          if exitstatus == 66
            actual_source = out.split("\n").last
            next "Expected #{name} (#{version}) to be installed from `#{source}`, was actually from `#{actual_source}`"
          end
          next "Command to check for inclusion of gem #{full_name} failed"
        end

        @errors.empty?
      end

      def does_not_match?(actual)
        @actual = actual
        check_the_bundle
        @errors = @expected.filter_map do |name|
          name, version = name.split(/\s+/, 2)
          require_path = name.tr("-", "/")
          ruby <<-R
            begin
              require 'bundler'
              Bundler.setup(#{groups})
            rescue Bundler::GemNotFound, Bundler::GitError
              exit 0
            end

            begin
              require '#{require_path}'
              name_constant = #{Spec::Builders.constantize(name)}
              if #{version.nil?} || name_constant == '#{version}'
                exit 64
              else
                exit 0
              end
            rescue LoadError, NameError
              exit 0
            end
          R
          next if exitstatus == 0
          next "command to check version of #{name} installed failed" unless exitstatus == 64
          next "expected #{name} to not be installed, but it was" if version.nil?
          next "expected #{name} (#{version}) not to be installed, but it was"
        end

        @errors.empty?
      end

      def failure_message
        "#{super} but:\n#{@errors.join("\n").gsub(/^/, "    ")}"
      end

      def failure_message_when_negated
        "#{super} but:\n#{@errors.join("\n").gsub(/^/, "    ")}"
      end

      private

      attr_reader :source, :groups

      def check_the_bundle
        raise ArgumentError, "`include_gems` needs `the_bundle`" unless @actual.is_a?(TheBundle)
      end

      def ruby(code)
        @example.ruby(code, @options.dup)
      end

      def out
        @example.out
      end

      def exitstatus
        @example.exitstatus
      end
    end

    class ReadAs < Expect::Equal
      def initialize(contents)
        super("read as", [contents]) {|actual| Expect.match_value?(contents, actual) }
      end

      def matches?(path)
        super(Bundler.read_file(path))
      end
    end

    def include_gems(*names, **options)
      IncludeGems.new(self, names, **options)
    end
    alias_method :include_gem, :include_gems

    def not_include_gems(...)
      Expect::Negated.new(include_gems(...))
    end

    def read_as(contents)
      ReadAs.new(contents)
    end

    def have_dep(*args)
      dep = Bundler::Dependency.new(*args)
      Expect::Matcher.new("have dep", args) {|deps| deps == [dep] }
    end

    def have_gem(*names)
      Expect::Matcher.new("have gem", names) {|specs| specs.map(&:full_name).sort == names.sort }
    end

    def plugin_should_be_installed(*names)
      in_app_plugins do
        names.each do |name|
          expect(Bundler::Plugin).to be_installed(name)
          path = Pathname.new(Bundler::Plugin.installed?(name))
          expect(path + "plugins.rb").to exist
        end
      end
    end

    def plugin_should_be_installed_with_version(name, version)
      in_app_plugins do
        expect(Bundler::Plugin).to be_installed(name)
        path = Pathname.new(Bundler::Plugin.installed?(name))

        expect(File.basename(path)).to eq("#{name}-#{version}")
        expect(path + "plugins.rb").to exist
      end
    end

    def plugin_should_not_be_installed(*names)
      in_app_plugins do
        names.each do |name|
          expect(Bundler::Plugin).not_to be_installed(name)
        end
      end
    end

    private

    # Reads the plugin index that a `bundle` command in the app uses, which is
    # the one of the app if it has a Gemfile.
    def in_app_plugins(&block)
      [:@index, :@root].each {|name| Bundler::Plugin.instance_variable_set(name, nil) }
      Dir.chdir(bundled_app, &block)
    end
  end
end
