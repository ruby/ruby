# frozen_string_literal: true

require "fileutils"
require_relative "../rubygems"
require_relative "user_interaction"

##
# Cleans up after a partially-failed uninstall or for an invalid
# Gem::Specification.
#
# If a specification was removed by hand this will remove any remaining files.
#
# If a corrupt specification was installed this will clean up warnings by
# removing the bogus specification.

class Gem::Doctor
  include Gem::UserInteraction

  ##
  # Maps a gem subdirectory to the files that are expected to exist in the
  # subdirectory.

  REPOSITORY_EXTENSION_MAP = [ # :nodoc:
    ["specifications", ".gemspec"],
    ["build_info",     ".info", ".mkmf.log", ".gem_make.out"],
    ["cache",          ".gem"],
    ["doc",            ""],
    ["extensions",     ""],
    ["gems",           ""],
    ["plugins",        ""],
  ].freeze

  missing =
    Gem::REPOSITORY_SUBDIRECTORIES.sort -
    REPOSITORY_EXTENSION_MAP.map {|(k,_)| k }.sort

  raise "Update REPOSITORY_EXTENSION_MAP, missing: #{missing.join ", "}" unless
    missing.empty?

  ##
  # Creates a new Gem::Doctor that will clean up +gem_repository+.  Only one
  # gem repository may be cleaned at a time.
  #
  # If +dry_run+ is true no files or directories will be removed.

  def initialize(gem_repository, dry_run = false)
    @gem_repository = gem_repository
    @dry_run        = dry_run

    @installed_specs = nil
    @other_ruby_gems = nil
  end

  ##
  # Specs installed in this gem repository

  def installed_specs # :nodoc:
    @installed_specs ||= Gem::Specification.map(&:full_name)
  end

  ##
  # Full names of the gems that other Rubies keep in this gem repository, which
  # are their default gems and the content-addressed gems for their ABI.  The
  # current Ruby does not load these specs.

  def other_ruby_gems # :nodoc:
    @other_ruby_gems ||=
      Dir.glob("specifications/*/*.gemspec", base: @gem_repository).filter_map do |path|
        directory = File.basename(File.dirname(path))
        next if directory == Gem.ruby_abi
        next unless directory == "default" || Gem::ContentAddress.valid_ruby_abi?(directory)

        File.basename(path, ".gemspec")
      end
  end

  ##
  # Are we doctoring a gem repository?  The installed specs do not tell, as
  # they include the default gems of the current Ruby for any directory.

  def gem_repository?
    Dir.glob("specifications/{,*/}*.gemspec", base: @gem_repository).any?
  end

  ##
  # Cleans up uninstalled files and invalid gem specifications

  def doctor
    @orig_home = Gem.dir
    @orig_path = Gem.path

    say "Checking #{@gem_repository}"

    Gem.use_paths @gem_repository.to_s

    unless gem_repository?
      say "This directory does not appear to be a RubyGems repository, " \
          "skipping"
      say
      return
    end

    doctor_children

    say
  ensure
    Gem.use_paths @orig_home, *@orig_path
  end

  ##
  # Cleans up children of this gem repository

  def doctor_children # :nodoc:
    REPOSITORY_EXTENSION_MAP.each do |sub_directory, *extensions|
      if sub_directory == "extensions"
        doctor_extensions
      else
        doctor_child sub_directory, *extensions
      end
    end
  end

  ##
  # Cleans up built extensions, which are installed for each gem in
  # <tt>extensions/&lt;platform&gt;/&lt;extension API version&gt;</tt>

  def doctor_extensions # :nodoc:
    return if File.symlink?(File.join(@gem_repository, "extensions"))

    platform_dirs = real_directories("extensions")
    api_version_dirs = platform_dirs.flat_map {|dir| real_directories(dir) }

    api_version_dirs.each {|dir| doctor_child dir, "" }
  end

  ##
  # Removes files in +sub_directory+ with any of +extensions+

  def doctor_child(sub_directory, *extensions) # :nodoc:
    directory = File.join(@gem_repository, sub_directory)

    Dir.entries(directory).sort.each do |ent|
      next if [".", ".."].include?(ent)

      child = File.join(directory, ent)
      next unless File.exist?(child)

      basename = strip_extension File.basename(child), extensions
      next if installed_specs.include? basename
      next if other_ruby_gems.include? basename
      next if sub_directory == "cache" && basename == "bundler"
      next if sub_directory == "gems" && File.fnmatch?(".*.lock", ent) && File.file?(child)
      next if /^rubygems-\d/.match?(basename)
      next if sub_directory == "specifications" && basename == "default"
      next if sub_directory.start_with?("plugins") && Gem.plugin_suffix_regexp =~ basename

      if ["specifications", "plugins"].include?(sub_directory) && File.directory?(child) &&
         Gem::ContentAddress.valid_ruby_abi?(ent)
        doctor_child(File.join(sub_directory, ent), *extensions) if ent == Gem.ruby_abi && !File.symlink?(child)
        next
      end

      type = File.directory?(child) ? "directory" : "file"

      action = if @dry_run
        "Extra"
      else
        FileUtils.rm_r(child)
        "Removed"
      end

      say "#{action} #{type} #{sub_directory}/#{File.basename(child)}"
    end
  rescue Errno::ENOENT
    # ignore
  end

  ##
  # Directories in +sub_directory+, relative to the gem repository.  Symlinks
  # are left out, as they may lead outside of the repository.

  def real_directories(sub_directory) # :nodoc:
    Dir.glob(File.join(sub_directory, "*"), base: @gem_repository).select do |dir|
      path = File.join(@gem_repository, dir)
      File.directory?(path) && !File.symlink?(path)
    end
  end

  ##
  # Removes the first of +extensions+ that +name+ ends with

  def strip_extension(name, extensions) # :nodoc:
    extension = extensions.find do |ext|
      !ext.empty? && name.end_with?(ext)
    end

    extension ? name.delete_suffix(extension) : name
  end
end
