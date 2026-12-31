# frozen_string_literal: true

require_relative "../ext"
require_relative "../user_interaction"

##
# Limits the gems that failed extension builds leave behind in a gem home.
# They stay unpacked for inspection, but have no gemspec, so neither
# <tt>gem list</tt> nor <tt>gem cleanup</tt> ever sees them.
#
# Only a gem with a failure log in +build_info+ is a candidate. A gem without
# a gemspec may just as well be in the middle of being installed.

class Gem::Ext::FailedBuilds # :nodoc:
  include Gem::UserInteraction

  LOG_SUFFIX = ".gem_make.out"

  private_constant :LOG_SUFFIX

  ##
  # Removes all but the newest failed builds in +gem_home+ and returns the full
  # names of the removed gems. +reported+ names the gems whose failure the user
  # is about to read, which are kept even when other builds failed after them.
  # This runs while that error is being raised, so nothing that goes wrong here
  # may replace it.

  def self.prune(gem_home, reported)
    new(gem_home).prune(Gem.configuration.failed_extension_limit, reported)
  rescue StandardError
    []
  end

  def initialize(gem_home)
    require "fileutils"

    @gem_home = File.realpath(gem_home)
    @gems_dir = File.join(@gem_home, "gems")
  end

  ##
  # Keeps the newest +limit+ failed builds. 0 keeps none.

  def prune(limit, reported)
    count = Integer(limit.to_s, 10, exception: false)

    if count.nil? || count.negative?
      alert_warning "Invalid failed_extension_limit value #{limit.inspect}, so no failed builds are removed. " \
                    "Expected a non-negative integer."
      return []
    end

    return [] unless inside_gem_home?(@gems_dir) && !insecure?(@gems_dir)

    names = logged_names
    names.each {|name| remove_interrupted(name) }

    failures = names.filter_map {|name| (time = failed_at(name)) && [time, name] }
    kept, others = failures.partition {|_, name| count > 0 && reported.include?(name) }
    old = others.sort.reverse.drop([count - kept.size, 0].max)
    old.filter_map {|time, name| name if remove(name, time) }
  end

  private

  # Anyone can swap files in such a directory while it is being removed.
  def insecure?(dir)
    stat = File.stat(dir)
    stat.world_writable? && !stat.sticky?
  end

  def logged_names
    Dir.glob("*#{LOG_SUFFIX}", base: File.join(@gem_home, "build_info")).
      map {|log| log.delete_suffix(LOG_SUFFIX) }.
      select {|name| name.valid_encoding? && Gem::Specification::VALID_NAME_PATTERN.match?(name) }
  end

  ##
  # When the build of the gem +name+ failed, or nil when what is in its
  # directory now did not come from a failed build.

  def failed_at(name)
    log = File.join(@gem_home, "build_info", "#{name}#{LOG_SUFFIX}")
    dir = File.join(@gems_dir, name)
    return unless inside_gem_home?(log) && inside_gem_home?(dir) && File.directory?(dir)

    # The log is older when the gem has been unpacked again since the failure.
    time = File.mtime(log)
    return if File.mtime(dir) > time

    time unless installed?(name) || skipped?(log)
  rescue SystemCallError
    nil
  end

  def installed?(name)
    Dir.glob("{,*/}#{name}.gemspec", base: File.join(@gem_home, "specifications")).any?
  end

  # A gem whose extconf.rb chose not to create a Makefile has a log as well,
  # but its installation carries on.
  def skipped?(log)
    File.open(log, "rb") {|io| io.each_line.any? {|line| line.start_with?("Skipping make for ") } }
  end

  # False when any part of +path+ below the gem home is a symlink.
  def inside_gem_home?(path)
    File.realpath(path) == path
  end

  def remove(name, time)
    with_free_lock(name) do
      next unless failed_at(name) == time

      extension_dirs = Dir.glob("extensions/*/*/#{name}", base: @gem_home).
        map {|dir| File.join(@gem_home, dir) }.
        select {|dir| inside_gem_home?(dir) }
      next if extension_dirs.any? {|dir| insecure?(File.dirname(dir)) }

      # Move the gem away first, so that an installer that does not take the
      # lock never unpacks into a directory that is still being removed.
      File.rename File.join(@gems_dir, name), removal_path(name)

      [*extension_dirs, removal_path(name)].each {|dir| FileUtils.remove_entry_secure dir }
      true
    end
  end

  def remove_interrupted(name)
    return unless File.exist?(removal_path(name))

    with_free_lock(name) { FileUtils.remove_entry_secure removal_path(name) }
  end

  def removal_path(name)
    File.join(@gems_dir, ".#{name}.removed")
  end

  ##
  # Yields while holding the lock that Gem::Installer#install takes for +name+,
  # or returns nil at once when another process has it.

  def with_free_lock(name)
    path = File.join(@gems_dir, ".#{name}.lock")
    mode = IO::RDWR | IO::CREAT | IO::BINARY
    mode |= IO::SHARE_DELETE if IO.const_defined?(:SHARE_DELETE)

    File.open(path, mode) do |io|
      next unless io.flock(File::LOCK_EX | File::LOCK_NB)
      # The previous holder removes the file, see Gem.open_file_with_lock
      next unless File.identical?(io, path)

      begin
        yield
      ensure
        FileUtils.rm_f path
      end
    end
  rescue SystemCallError, ArgumentError # raised by remove_entry_secure
    nil
  end
end
