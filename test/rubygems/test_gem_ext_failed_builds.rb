# frozen_string_literal: true

require_relative "helper"
require "open3"
require "rubygems/ext/failed_builds"

class TestGemExtFailedBuilds < Gem::TestCase
  def setup
    super

    @gems_dir = File.join @gemhome, "gems"
    @log_dir = File.join @gemhome, "build_info"
    @ui = Gem::MockGemUi.new
    @limit = Gem.configuration.failed_extension_limit

    # File.umask is not atomic across threads there, so tests that download gems can
    # leave the umask at 0, and nothing is removed from world-writable directories.
    pend "the umask is unreliable on TruffleRuby" if RUBY_ENGINE == "truffleruby"
  end

  def teardown
    Gem.configuration.failed_extension_limit = @limit

    super
  end

  def test_prune_keeps_newest_across_gems
    failed_build "a-1", 50
    failed_build "a-2", 40
    failed_build "b-1", 30
    failed_build "a-3", 20
    failed_build "c-1", 10

    assert_equal %w[a-1 a-2], prune.sort

    assert_equal %w[a-3 b-1 c-1], Dir.children(@gems_dir).sort
    assert_equal %w[a-3 b-1 c-1], extension_dirs
    assert_path_exist log_path("a-1")
  end

  def test_prune_limit
    failed_build "a-1", 20
    failed_build "a-2", 10
    Gem.configuration.failed_extension_limit = 1

    assert_equal %w[a-1], prune
    assert_equal %w[a-2], Dir.children(@gems_dir)
  end

  def test_prune_zero_keeps_nothing
    failed_build "a-1", 20
    failed_build "a-2", 10
    Gem.configuration.failed_extension_limit = 0

    assert_equal %w[a-1 a-2], prune(reported: %w[a-2]).sort
    assert_empty Dir.children(@gems_dir)
  end

  def test_prune_keeps_reported_gem_when_others_failed_after_it
    failed_build "a-1", 40
    failed_build "b-1", 30
    failed_build "c-1", 20
    failed_build "d-1", 10
    Gem.configuration.failed_extension_limit = 2

    assert_equal %w[b-1 c-1], prune(reported: %w[a-1]).sort
    assert_equal %w[a-1 d-1], Dir.children(@gems_dir).sort
  end

  def test_prune_keeps_reported_gems_over_the_limit
    failed_build "a-1", 30
    failed_build "b-1", 20
    failed_build "c-1", 10
    Gem.configuration.failed_extension_limit = 1

    assert_equal %w[c-1], prune(reported: %w[a-1 b-1])
  end

  def test_prune_invalid_limit_keeps_everything
    5.times {|i| failed_build "a-#{i}", 10 + i }

    ["many", -1, nil, 1.5].each do |limit|
      Gem.configuration.failed_extension_limit = limit

      assert_empty prune
    end

    assert_equal 5, Dir.children(@gems_dir).size
    assert_match(/Invalid failed_extension_limit value "many"/, @ui.error)
  end

  def test_prune_ignores_gem_without_failure_log
    FileUtils.mkdir_p File.join(@gems_dir, "a-1")

    assert_equal %w[b-1], prune_all_but_newest("b-1")
    assert_path_exist File.join(@gems_dir, "a-1")
  end

  def test_prune_ignores_installed_gem
    ["", "default", "3.4"].each_with_index do |dir, i|
      failed_build "a-#{i}", 50
      write_file File.join(@gemhome, "specifications", dir, "a-#{i}.gemspec")
    end

    assert_equal %w[b-1], prune_all_but_newest("b-1")
    assert_equal %w[a-0 a-1 a-2 newest-1], Dir.children(@gems_dir).sort
  end

  def test_prune_ignores_gem_unpacked_again_since_the_failure
    failed_build "a-1", 50
    FileUtils.touch File.join(@gems_dir, "a-1"), mtime: Time.now - 40

    assert_equal %w[b-1], prune_all_but_newest("b-1")
    assert_path_exist File.join(@gems_dir, "a-1")
  end

  def test_prune_ignores_gem_whose_extension_was_skipped
    failed_build "a-1", 50, log: "No Makefile found\nSkipping make for extconf.rb as no Makefile was found.\n"

    assert_equal %w[b-1], prune_all_but_newest("b-1")
    assert_path_exist File.join(@gems_dir, "a-1")
  end

  def test_prune_ignores_locked_gem
    failed_build "a-1", 50
    lock = File.join @gems_dir, ".a-1.lock"

    File.open lock, "w" do |io|
      io.flock File::LOCK_EX

      assert_equal %w[b-1], prune_all_but_newest("b-1")
    end

    assert_path_exist File.join(@gems_dir, "a-1")
    assert_path_exist lock
  end

  def test_prune_leaves_no_lock_file
    failed_build "a-1", 50

    assert_equal %w[a-1 b-1], prune_all_but_newest("b-1").sort
    assert_equal %w[newest-1], Dir.children(@gems_dir)
  end

  def test_prune_finishes_interrupted_removal
    failed_build "a-1", 50
    File.rename File.join(@gems_dir, "a-1"), File.join(@gems_dir, ".a-1.removed")

    assert_empty prune
    assert_empty Dir.children(@gems_dir)
  end

  def test_prune_ignores_log_that_does_not_name_a_gem
    FileUtils.mkdir_p @gems_dir
    ["", ".", "..", "a b"].each do |name|
      write_file log_path(name)
    end
    FileUtils.mkdir_p File.join(@gems_dir, "a b")

    assert_equal %w[b-1], prune_all_but_newest("b-1")
    assert_equal ["a b", "newest-1"], Dir.children(@gems_dir).sort
    assert_path_exist @log_dir
  end

  def test_prune_ignores_log_with_broken_name
    FileUtils.mkdir_p @log_dir
    begin
      File.write File.join(@log_dir, "\xFF.gem_make.out"), ""
    rescue SystemCallError, ArgumentError
      pend "the filesystem rejects broken file names"
    end

    assert_equal %w[b-1], prune_all_but_newest("b-1")
  end

  def test_prune_does_not_raise
    failed_build "a-1", 50
    failed_build "a-2", 10
    Gem.configuration.failed_extension_limit = 1

    Dir.stub :glob, proc { raise ArgumentError } do
      assert_empty prune
    end
  end

  def test_prune_ignores_symlinked_gem
    pend "symlinks not supported" unless symlink_supported?

    failed_build "a-1", 50
    outside = move_outside File.join(@gems_dir, "a-1")

    assert_equal %w[b-1], prune_all_but_newest("b-1")
    assert_path_exist File.join(outside, "extconf.rb")
    assert File.symlink?(File.join(@gems_dir, "a-1"))
  end

  def test_prune_ignores_symlinked_gems_directory
    pend "symlinks not supported" unless symlink_supported?

    failed_build "a-1", 50
    failed_build "a-2", 10
    outside = move_outside @gems_dir
    Gem.configuration.failed_extension_limit = 1

    assert_empty prune
    assert_equal %w[a-1 a-2], Dir.children(outside).sort
  end

  def test_prune_keeps_what_symlinks_in_the_gem_point_to
    pend "symlinks not supported" unless symlink_supported?

    failed_build "a-1", 50
    outside = File.join @tempdir, "outside"
    write_file File.join(outside, "file")
    File.symlink outside, File.join(@gems_dir, "a-1", "ext", "link")

    assert_equal %w[a-1 b-1], prune_all_but_newest("b-1").sort
    assert_path_exist File.join(outside, "file")
  end

  def test_prune_ignores_symlinked_extension_directory
    pend "symlinks not supported" unless symlink_supported?

    failed_build "a-1", 50
    outside = move_outside File.join(@gemhome, "extensions")

    assert_equal %w[a-1 b-1], prune_all_but_newest("b-1").sort
    assert_path_exist File.join(outside, "platform", "abi", "a-1")
  end

  def test_prune_symlinked_gem_home
    pend "symlinks not supported" unless symlink_supported?

    failed_build "a-1", 50
    failed_build "a-2", 10
    link = File.join @tempdir, "link"
    File.symlink @gemhome, link
    Gem.configuration.failed_extension_limit = 1

    assert_equal %w[a-1], prune(link)
  end

  def test_prune_ignores_insecure_gems_directory
    pend "chmod not supported" if Gem.win_platform?

    failed_build "a-1", 50
    failed_build "a-2", 10
    File.chmod 0o777, @gems_dir
    Gem.configuration.failed_extension_limit = 1

    assert_empty prune
    assert_path_exist File.join(@gems_dir, "a-1")
  end

  def test_prune_ignores_insecure_extension_directory
    pend "chmod not supported" if Gem.win_platform?

    failed_build "a-1", 50
    failed_build "a-2", 10
    File.chmod 0o777, File.join(@gemhome, "extensions", "platform", "abi")
    Gem.configuration.failed_extension_limit = 1

    assert_empty prune
    assert_equal %w[a-1 a-2], Dir.children(@gems_dir).sort
  end

  # Bundler loads the file before anything else that defines Gem::Ext when a
  # download fails.
  def test_load_without_installer
    code = "require 'rubygems/ext/failed_builds'; print Gem::Ext::FailedBuilds"
    output, _, status = Open3.capture3(*ruby_with_rubygems_in_load_path, "-e", code)

    assert_equal "Gem::Ext::FailedBuilds", output
    assert_predicate status, :success?
  end

  def test_prune_missing_gem_home
    assert_empty prune(File.join(@tempdir, "missing"))
  end

  private

  def prune(gem_home = @gemhome, reported: [])
    use_ui @ui do
      Gem::Ext::FailedBuilds.prune gem_home, reported
    end
  end

  # Adds failures of +name+ and of a newer gem, and keeps only one of them, so
  # that +name+ shows that something was removed at all.
  def prune_all_but_newest(name)
    failed_build name, 30
    failed_build "newest-1", 10
    Gem.configuration.failed_extension_limit = 1

    prune
  end

  def failed_build(name, seconds_ago, log: "extconf failed, exit code 1\n")
    dir = File.join @gems_dir, name
    time = Time.now - seconds_ago

    write_file File.join(dir, "extconf.rb")
    FileUtils.mkdir_p File.join(dir, "ext")
    FileUtils.mkdir_p File.join(@gemhome, "extensions", "platform", "abi", name)
    write_file(log_path(name)) {|io| io.write log }

    FileUtils.touch [dir, log_path(name)], mtime: time
  end

  def log_path(name)
    File.join @log_dir, "#{name}.gem_make.out"
  end

  def extension_dirs
    Dir.children(File.join(@gemhome, "extensions", "platform", "abi")).sort
  end

  def move_outside(path)
    outside = File.join @tempdir, "outside"
    mtime = File.mtime path
    FileUtils.mv path, outside
    FileUtils.touch outside, mtime: mtime
    File.symlink outside, path
    outside
  end
end
