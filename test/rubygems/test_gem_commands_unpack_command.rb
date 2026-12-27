# frozen_string_literal: true

require_relative "helper"
require "rubygems/commands/unpack_command"

class TestGemCommandsUnpackCommand < Gem::TestCase
  def setup
    super

    Dir.chdir @tempdir do
      @cmd = Gem::Commands::UnpackCommand.new
    end
  end

  def test_find_in_cache
    util_make_gems

    assert_equal(
      @cmd.find_in_cache(File.basename(@a1.cache_file)),
      @a1.cache_file,
      "found a-1.gem in the cache"
    )
  end

  def test_get_path
    specs = spec_fetcher do |fetcher|
      fetcher.gem "a", 1
    end

    dep = Gem::Dependency.new "a", 1
    assert_equal(
      @cmd.get_path(dep),
      specs["a-1"].cache_file,
      "fetches a-1 and returns the cache path"
    )

    FileUtils.rm specs["a-1"].cache_file

    assert_equal(
      @cmd.get_path(dep),
      specs["a-1"].cache_file,
      "when removed from cache, refetches a-1"
    )
  end

  def test_execute
    util_make_gems

    @cmd.options[:args] = %w[a b]

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, "a-3.a")), "a should be unpacked"
    assert File.exist?(File.join(@tempdir, "b-2")),   "b should be unpacked"
  end

  def test_execute_gem_path
    spec_fetcher do |fetcher|
      fetcher.gem "a", "3.a"
    end

    Gem.clear_paths

    gemhome2 = File.join @tempdir, "gemhome2"

    Gem.use_paths gemhome2, [gemhome2, @gemhome]

    @cmd.options[:args] = %w[a]

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, "a-3.a"))
  end

  def test_execute_gem_path_missing
    spec_fetcher

    Gem.clear_paths

    gemhome2 = File.join @tempdir, "gemhome2"

    Gem.use_paths gemhome2, [gemhome2, @gemhome]

    @cmd.options[:args] = %w[z]

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert_equal "", @ui.output
  end

  def test_execute_remote
    spec_fetcher do |fetcher|
      fetcher.download "a", 1
      fetcher.download "a", 2
    end

    Gem.configuration.verbose = :really
    @cmd.options[:args] = %w[a]

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, "a-2")), "a should be unpacked"
  end

  def test_execute_spec
    util_make_gems

    @cmd.options[:args] = %w[a b]
    @cmd.options[:spec] = true

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, "a-3.a.gemspec"))
    assert File.exist?(File.join(@tempdir, "b-2.gemspec"))
  end

  def test_execute_spec_target
    util_make_gems

    @cmd.options[:args] = %w[a b]
    @cmd.options[:target] = "specs"
    @cmd.options[:spec] = true

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, "specs/a-3.a.gemspec"))
    assert File.exist?(File.join(@tempdir, "specs/b-2.gemspec"))
  end

  def test_execute_sudo
    pend "Cannot perform this test on windows (chmod)" if Gem.win_platform?

    util_make_gems

    FileUtils.chmod 0o555, @gemhome

    @cmd.options[:args] = %w[b]

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, "b-2")), "b should be unpacked"
  ensure
    FileUtils.chmod 0o755, @gemhome
  end

  def test_execute_with_target_option
    util_make_gems

    target = "with_target"
    @cmd.options[:args] = %w[a]
    @cmd.options[:target] = target

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert File.exist?(File.join(@tempdir, target, "a-3.a"))
  end

  def test_execute_gem_path_with_tilde
    gem_path = util_build_renamed_gem "~.gem"
    target = File.join @tempdir, "with_target"

    @cmd.options[:args] = [gem_path]
    @cmd.options[:target] = target

    use_ui @ui do
      @cmd.execute
    end

    assert_path_exist File.join(target, "~", "lib", "code.rb")
    assert_path_not_exist File.join(Dir.home, "lib", "code.rb")
  end

  def test_execute_gem_path_with_dots
    target = File.join @tempdir, "parent", "with_target"

    @cmd.options[:args] = [util_build_renamed_gem("..gem"), util_build_renamed_gem("...gem")]
    @cmd.options[:target] = target

    use_ui @ui do
      e = assert_raise(Gem::MockGemUi::TermError) { @cmd.execute }
      assert_equal 1, e.exit_code
    end

    assert_empty @ui.output
    assert_match(%r{Cannot unpack '.*/\.\.gem'}, @ui.error)
    assert_match(%r{Cannot unpack '.*/\.\.\.gem'}, @ui.error)
    assert_path_not_exist File.join(@tempdir, "parent")
  end

  def test_execute_gem_path_with_dots_continues
    target = File.join @tempdir, "with_target"

    @cmd.options[:args] = [File.join(@tempdir, "..gem"), util_build_renamed_gem("b.gem")]
    @cmd.options[:target] = target

    use_ui @ui do
      e = assert_raise(Gem::MockGemUi::TermError) { @cmd.execute }
      assert_equal 1, e.exit_code
    end

    assert_path_exist File.join(target, "b", "lib", "code.rb")
  end

  def test_execute_exact_match
    foo_spec = util_spec "foo"
    foo_bar_spec = util_spec "foo_bar"

    use_ui @ui do
      Dir.chdir @tempdir do
        Gem::Package.build foo_spec
        Gem::Package.build foo_bar_spec
      end
    end

    foo_path = File.join(@tempdir, "#{foo_spec.full_name}.gem")
    foo_bar_path = File.join(@tempdir, "#{foo_bar_spec.full_name}.gem")
    Gem::Installer.at(foo_path).install
    Gem::Installer.at(foo_bar_path).install

    @cmd.options[:args] = %w[foo]

    use_ui @ui do
      Dir.chdir @tempdir do
        @cmd.execute
      end
    end

    assert_path_exist File.join(@tempdir, foo_spec.full_name)
  end

  def test_handle_options_metadata
    refute @cmd.options[:spec]

    @cmd.send :handle_options, %w[--spec a]

    assert @cmd.options[:spec]
  end

  private

  def util_build_renamed_gem(file_name)
    spec = util_spec "a", 1 do |s|
      s.files = %w[lib/code.rb]
    end
    write_file File.join(@tempdir, "lib", "code.rb")

    gem_path = File.join @tempdir, "renamed", file_name
    FileUtils.mkdir_p File.dirname(gem_path)

    use_ui @ui do
      Dir.chdir @tempdir do
        FileUtils.mv Gem::Package.build(spec), gem_path
      end
    end
    @ui = Gem::MockGemUi.new

    gem_path
  end
end
