# frozen_string_literal: true

require_relative "helper"
require "rubygems/doctor"

class TestGemDoctor < Gem::TestCase
  def gem(name)
    spec = quick_gem name do |gem|
      gem.files = %W[lib/#{name}.rb Rakefile]
    end

    write_file File.join(*%W[gems #{spec.full_name} lib #{name}.rb])
    write_file File.join(*%W[gems #{spec.full_name} Rakefile])

    spec
  end

  def test_doctor
    a = gem "a"
    b = gem "b"
    c = gem "c"

    Gem.use_paths @userhome, @gemhome

    FileUtils.rm b.spec_file

    lock_file = File.join(@gemhome, "gems", ".#{a.full_name}.lock")
    FileUtils.touch lock_file

    File.open c.spec_file, "w" do |io|
      io.write "this will raise an exception when evaluated."
    end

    assert_path_exist File.join(a.gem_dir, "Rakefile")
    assert_path_exist File.join(a.gem_dir, "lib", "a.rb")

    assert_path_exist b.gem_dir
    assert_path_not_exist b.spec_file

    assert_path_exist c.gem_dir
    assert_path_exist c.spec_file

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_path_exist File.join(a.gem_dir, "Rakefile")
    assert_path_exist File.join(a.gem_dir, "lib", "a.rb")
    assert_path_exist lock_file

    assert_path_not_exist b.gem_dir
    assert_path_not_exist b.spec_file

    assert_path_not_exist c.gem_dir
    assert_path_not_exist c.spec_file

    expected = <<-OUTPUT
Checking #{@gemhome}
Removed file specifications/c-2.gemspec
Removed directory gems/b-2
Removed directory gems/c-2

    OUTPUT

    assert_equal expected, @ui.output

    assert_equal Gem.dir,  @userhome
    assert_equal Gem.path, [@gemhome, @userhome]
  end

  def test_doctor_dry_run
    a = gem "a"
    b = gem "b"
    c = gem "c"

    Gem.use_paths @userhome, @gemhome

    FileUtils.rm b.spec_file

    File.open c.spec_file, "w" do |io|
      io.write "this will raise an exception when evaluated."
    end

    assert_path_exist File.join(a.gem_dir, "Rakefile")
    assert_path_exist File.join(a.gem_dir, "lib", "a.rb")

    assert_path_exist b.gem_dir
    assert_path_not_exist b.spec_file

    assert_path_exist c.gem_dir
    assert_path_exist c.spec_file

    doctor = Gem::Doctor.new @gemhome, true

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_path_exist File.join(a.gem_dir, "Rakefile")
    assert_path_exist File.join(a.gem_dir, "lib", "a.rb")

    assert_path_exist b.gem_dir
    assert_path_not_exist b.spec_file

    assert_path_exist c.gem_dir
    assert_path_exist c.spec_file

    expected = <<-OUTPUT
Checking #{@gemhome}
Extra file specifications/c-2.gemspec
Extra directory gems/b-2
Extra directory gems/c-2

    OUTPUT

    assert_equal expected, @ui.output

    assert_equal Gem.dir,  @userhome
    assert_equal Gem.path, [@gemhome, @userhome]
  end

  def test_doctor_keeps_build_logs_of_installed_gems
    a = gem "a"

    Gem.use_paths @userhome, @gemhome

    build_info_dir = File.join @gemhome, "build_info"
    FileUtils.mkdir_p build_info_dir

    kept = ["#{a.full_name}.mkmf.log", "#{a.full_name}.gem_make.out"].map do |name|
      File.join build_info_dir, name
    end
    stale = File.join build_info_dir, "b-2.gem_make.out"

    FileUtils.touch kept + [stale]

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    kept.each {|path| assert_path_exist path }
    assert_path_not_exist stale
  end

  def test_doctor_removes_only_extensions_of_uninstalled_gems
    a = gem "a"

    Gem.use_paths @userhome, @gemhome

    other_ruby_dir = File.join @gemhome, "extensions", "other-platform", "9.9.0"

    kept = [a.extension_dir, File.join(other_ruby_dir, a.full_name)]
    stale = [File.join(a.extensions_dir, "b-2"), File.join(other_ruby_dir, "b-2")]

    (kept + stale).each do |dir|
      FileUtils.mkdir_p dir
      FileUtils.touch File.join(dir, "gem.build_complete")
    end

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    kept.each {|dir| assert_path_exist File.join(dir, "gem.build_complete") }
    stale.each {|dir| assert_path_not_exist dir }

    removed = stale.map {|dir| dir.delete_prefix("#{@gemhome}/") }.sort
    expected = <<-OUTPUT
Checking #{@gemhome}
Removed directory #{removed[0]}
Removed directory #{removed[1]}

    OUTPUT

    assert_equal expected, @ui.output
  end

  def test_doctor_does_not_follow_symlinks_in_extensions
    pend "symlinks not supported" unless symlink_supported?

    a = gem "a"

    Gem.use_paths @userhome, @gemhome

    platform_dir = File.dirname a.extensions_dir
    outside_dir = File.join @tempdir, "outside_repository"

    [platform_dir, File.dirname(platform_dir)].each do |link|
      outside_path = File.join outside_dir, a.extensions_dir.delete_prefix(link), "b-2"
      FileUtils.mkdir_p outside_path

      FileUtils.rm_rf link
      FileUtils.mkdir_p File.dirname(link)
      File.symlink outside_dir, link

      doctor = Gem::Doctor.new @gemhome

      capture_output do
        use_ui @ui do
          doctor.doctor
        end
      end

      assert File.symlink?(link)
      assert_path_exist outside_path
    end
  end

  def test_doctor_loads_fileutils
    a = gem "a"
    b = gem "b"

    FileUtils.rm b.spec_file

    env = { "GEM_HOME" => @gemhome, "GEM_PATH" => @gemhome }
    script = 'require "rubygems/doctor"; Gem::Doctor.new(Gem.dir).doctor'
    output = IO.popen(env, [*ruby_with_rubygems_in_load_path, "-e", script], err: [:child, :out], &:read)

    assert Process.last_status.success?, output
    assert_path_exist a.gem_dir
    assert_path_not_exist b.gem_dir
  end

  def test_doctor_keeps_abi_scoped_plugins
    gem "a"

    Gem.use_paths @userhome, @gemhome

    kept = [Gem.ruby_abi, "9.9"].map do |ruby_abi|
      File.join Gem.plugindir(@gemhome), ruby_abi, "ca_gem_plugin.rb"
    end
    stale = File.join Gem.plugindir(@gemhome), Gem.ruby_abi, "badly_named.rb"

    (kept + [stale]).each do |path|
      FileUtils.mkdir_p File.dirname(path)
      FileUtils.touch path
    end

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    kept.each {|path| assert_path_exist path }
    assert_path_not_exist stale
  end

  def test_doctor_keeps_gems_of_other_rubies
    a = gem "a"

    Gem.use_paths @userhome, @gemhome

    name = "ca_gem-1-deadbeef"
    kept = [
      File.join(@gemhome, "specifications", "9.9", "#{name}.gemspec"),
      File.join(@gemhome, "cache", "#{name}.gem"),
      File.join(@gemhome, "gems", name, "lib", "ca_gem.rb"),
      File.join(@gemhome, "extensions", Gem::Platform.local.to_s, "9.9.0", name, "gem.build_complete"),
    ]
    stale = File.join @gemhome, "gems", "ca_gem-1-aabbccdd", "lib", "ca_gem.rb"

    (kept + [stale]).each do |path|
      FileUtils.mkdir_p File.dirname(path)
      FileUtils.touch path
    end

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_path_exist a.gem_dir
    kept.each {|path| assert_path_exist path }
    assert_path_not_exist File.dirname(stale, 2)
  end

  def test_doctor_keeps_default_gems_of_other_rubies
    other_home = File.join @tempdir, "other_ruby"
    kept = [
      File.join(other_home, "specifications", "default", "default-1.gemspec"),
      File.join(other_home, "gems", "default-1", "exe", "default"),
      File.join(other_home, "extensions", Gem::Platform.local.to_s, "9.9.0", "default-1", "gem.build_complete"),
    ]

    kept.each do |path|
      FileUtils.mkdir_p File.dirname(path)
      FileUtils.touch path
    end

    install_default_gems new_default_spec("mine", "1")

    doctor = Gem::Doctor.new other_home

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    kept.each {|path| assert_path_exist path }
  end

  def test_doctor_keeps_git_cache
    gem "a"

    Gem.use_paths @userhome, @gemhome

    git_cache = File.join @gemhome, "cache", "bundler", "git", "a-0123456789"
    FileUtils.mkdir_p git_cache

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_path_exist git_cache
  end

  def test_doctor_non_gem_home_with_default_gems
    install_default_gems new_default_spec("default", "1")

    other_dir = File.join @tempdir, "other"
    paths = [File.join(other_dir, "doc", "manual.md"), File.join(other_dir, "gems", "mine", "a.rb")]

    paths.each do |path|
      FileUtils.mkdir_p File.dirname(path)
      FileUtils.touch path
    end

    doctor = Gem::Doctor.new other_dir

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    paths.each {|path| assert_path_exist path }
    assert_match "does not appear to be a RubyGems repository", @ui.output
  end

  def test_doctor_non_gem_home
    other_dir = File.join @tempdir, "other", "dir"

    FileUtils.mkdir_p other_dir

    doctor = Gem::Doctor.new @tempdir

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_path_exist other_dir

    expected = <<-OUTPUT
Checking #{@tempdir}
This directory does not appear to be a RubyGems repository, skipping

    OUTPUT

    assert_equal expected, @ui.output
  end

  def test_doctor_child_missing
    doctor = Gem::Doctor.new @gemhome

    doctor.doctor_child "missing", ""

    assert true # count
  end

  def test_doctor_badly_named_plugins
    gem "a"

    Gem.use_paths @gemhome.to_s

    FileUtils.mkdir_p Gem.plugindir
    bad_plugin = File.join(Gem.plugindir, "a_badly_named_file.rb")
    write_file bad_plugin

    doctor = Gem::Doctor.new @gemhome

    capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    # assert_path_not_exist bad_plugin

    expected = <<-OUTPUT
Checking #{@gemhome}
Removed file plugins/a_badly_named_file.rb

    OUTPUT

    assert_equal expected, @ui.output
  end

  def test_gem_repository_eh
    doctor = Gem::Doctor.new @gemhome

    refute doctor.gem_repository?, "no gems installed"

    install_specs util_spec "a"

    doctor = Gem::Doctor.new @gemhome

    assert doctor.gem_repository?, "gems installed"
  end

  def test_doctor_preserves_valid_abi_scoped_gemspec
    spec = util_ca_spec "ca_gem", "1", "aabbccdd",
      required_ruby_version: "~> #{Gem.ruby_abi}.0",
      platform: Gem::Platform.local.to_s
    abi_dir = File.join @gemhome, "specifications", Gem.ruby_abi
    FileUtils.mkdir_p abi_dir
    gemspec_path = File.join(abi_dir, "#{spec.full_name}.gemspec")
    File.write gemspec_path, spec.to_ruby_for_cache

    doctor = Gem::Doctor.new @gemhome

    use_ui @ui do
      doctor.doctor
    end

    assert_path_exist abi_dir
    assert_path_exist gemspec_path
  end

  def test_doctor_removes_corrupt_abi_scoped_gemspec
    install_specs util_spec "regular_gem"

    spec = util_ca_spec "ca_gem", "1", "aabbccdd",
      required_ruby_version: "~> #{Gem.ruby_abi}.0",
      platform: Gem::Platform.local.to_s
    abi_dir = File.join @gemhome, "specifications", Gem.ruby_abi
    FileUtils.mkdir_p abi_dir
    gemspec_path = File.join(abi_dir, "#{spec.full_name}.gemspec")
    File.write gemspec_path, spec.to_ruby_for_cache

    corrupt_path = File.join(abi_dir, "corrupt_gem-1-deadbeef.gemspec")
    File.write corrupt_path, "this will raise an exception when evaluated."

    doctor = Gem::Doctor.new @gemhome

    _, err = capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_include err, "Invalid gemspec"
    assert_path_exist abi_dir
    assert_path_exist gemspec_path
    assert_path_not_exist corrupt_path
  end

  def test_doctor_preserves_other_abi_dir
    install_specs util_spec "regular_gem"

    abi_dir = File.join @gemhome, "specifications", "9.9"
    FileUtils.mkdir_p abi_dir
    gemspec_path = File.join(abi_dir, "other_ruby_gem-1-deadbeef.gemspec")
    File.write gemspec_path, "belongs to another Ruby installation"

    doctor = Gem::Doctor.new @gemhome

    use_ui @ui do
      doctor.doctor
    end

    assert_path_exist abi_dir
    assert_path_exist gemspec_path
  end

  def test_doctor_does_not_recurse_into_abi_symlink
    pend "symlinks not supported" unless symlink_supported?

    install_specs util_spec "regular_gem"

    target_dir = File.join @tempdir, "outside_repository"
    FileUtils.mkdir_p target_dir
    outside_path = File.join(target_dir, "outside_gem-1-deadbeef.gemspec")
    File.write outside_path, "outside the gem repository"

    link = File.join @gemhome, "specifications", Gem.ruby_abi
    File.symlink target_dir, link

    doctor = Gem::Doctor.new @gemhome

    _, err = capture_output do
      use_ui @ui do
        doctor.doctor
      end
    end

    assert_include err, "Invalid gemspec"
    assert File.symlink?(link)
    assert_path_exist outside_path
  end

  def test_doctor_preserves_empty_abi_dir
    install_specs util_spec "regular_gem"
    abi_dir = File.join @gemhome, "specifications", Gem.ruby_abi
    FileUtils.mkdir_p abi_dir

    doctor = Gem::Doctor.new @gemhome

    use_ui @ui do
      doctor.doctor
    end

    assert_path_exist abi_dir
  end
end
