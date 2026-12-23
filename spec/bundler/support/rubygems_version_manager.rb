# frozen_string_literal: true

require_relative "options"
require_relative "env"
require_relative "subprocess"

class RubygemsVersionManager
  include Spec::Options
  include Spec::Env
  include Spec::Subprocess

  def initialize(source)
    @source = source
  end

  def switch
    return if use_system?

    assert_system_features_not_loaded!

    reexec_if_needed
  end

  def assert_system_features_not_loaded!
    at_exit do
      rubylibdir = RbConfig::CONFIG["rubylibdir"]

      rubygems_path = rubylibdir + "/rubygems"
      rubygems_default_path = rubygems_path + "/defaults"

      bundler_path = rubylibdir + "/bundler"

      bad_loaded_features = $LOADED_FEATURES.select do |loaded_feature|
        (loaded_feature.start_with?(rubygems_path) && !loaded_feature.start_with?(rubygems_default_path)) ||
          loaded_feature.start_with?(bundler_path)
      end

      errors = if bad_loaded_features.any?
        all_commands_output + "the following features were incorrectly loaded:\n#{bad_loaded_features.join("\n")}"
      end

      raise errors if errors
    end
  end

  def source_is_path?
    File.directory?(expanded_source)
  end

  # Extracts the RubyGems of the target tag from this repository and returns its
  # lib dir. The Bundler next to it is left out, since it would shadow the one
  # under test.
  def export_target_tag
    sha = git("rev-parse --verify #{target_tag}^{commit}", source_root).strip
    export_path = File.join(source_root, "tmp", "rubygems-#{sha}")

    unless File.directory?(export_path)
      require "fileutils"
      work_path = "#{export_path}.#{Process.pid}"
      FileUtils.mkdir_p(work_path)
      git("archive --format=tar --output=#{work_path}.tar #{sha} lib", source_root)
      sh("tar -xf #{File.basename(work_path)}.tar -C #{File.basename(work_path)}", dir: File.dirname(work_path))
      FileUtils.rm_rf(["#{work_path}.tar", "#{work_path}/lib/bundler", "#{work_path}/lib/bundler.rb"])
      begin
        File.rename(work_path, export_path)
      rescue SystemCallError
        # Another process may have exported the same tag in the meantime.
        FileUtils.rm_rf(work_path)
        raise unless File.directory?(export_path)
      end
    end

    File.join(export_path, "lib")
  end

  private

  def use_system?
    @source.nil?
  end

  def reexec_if_needed
    return unless rubygems_unrequire_needed?

    require "rbconfig"

    cmd = [RbConfig.ruby, $0, *ARGV].compact

    ENV["RUBYOPT"] = opt_add("-I#{File.join(expanded_source, "lib")}", opt_remove("--disable-gems", ENV["RUBYOPT"]))

    exec(ENV, *cmd)
  end

  def rubygems_unrequire_needed?
    require "rubygems"
    !$LOADED_FEATURES.include?(File.join(expanded_source, "lib/rubygems.rb"))
  end

  def target_tag
    @target_tag ||= resolve_target_tag
  end

  def expanded_source
    @expanded_source ||= File.expand_path(@source, source_root)
  end

  def source_root
    @source_root ||= File.expand_path(ruby_core? ? "../../.." : "../..", __dir__)
  end

  def resolve_target_tag
    return "v#{@source}" if @source.match?(/^\d/)

    @source
  end
end
