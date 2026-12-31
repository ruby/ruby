# frozen_string_literal: true

require_relative "package/tar_test_case"
require "rubygems/openssl"

class TestGemPackage < Gem::Package::TarTestCase
  def setup
    super

    @spec = quick_gem "a" do |s|
      s.description = "π"
      s.files = %w[lib/code.rb]
    end

    util_build_gem @spec

    @gem = @spec.cache_file

    @destination = File.join @tempdir, "extract"

    FileUtils.mkdir_p @destination
  end

  def test_class_new_old_format
    pend "jruby can't require the simple_gem file" if Gem.java_platform?
    require_relative "simple_gem"
    File.open "old_format.gem", "wb" do |io|
      io.write SIMPLE_GEM
    end

    package = Gem::Package.new "old_format.gem"

    assert package.spec
  end

  def test_class_new_old_format_forwards_security_policy
    pend "jruby can't require the simple_gem file" if Gem.java_platform?
    pend "openssl is missing" unless Gem::HAVE_OPENSSL
    require_relative "simple_gem"
    File.open "old_format.gem", "wb" do |io|
      io.write SIMPLE_GEM
    end

    package = Gem::Package.new "old_format.gem", Gem::Security::HighSecurity

    e = assert_raise Gem::Security::Exception do
      package.verify
    end

    assert_equal "old format gems do not contain signatures " \
                 "and cannot be verified",
                 e.message
  end

  def test_add_checksums
    gem_io = StringIO.new

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]
    spec.date = Time.at 0
    spec.rubygems_version = Gem::Version.new "0"

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec
    package.build_time = 1 # 0 uses current time
    package.setup_signer

    Gem::Package::TarWriter.new gem_io do |gem|
      package.add_metadata gem
      package.add_contents gem
      package.add_checksums gem
    end

    gem_io.rewind

    reader = Gem::Package::TarReader.new gem_io

    checksums = nil
    tar       = nil

    reader.each_entry do |entry|
      case entry.full_name
      when "checksums.yaml.gz" then
        Zlib::GzipReader.wrap entry do |io|
          checksums = io.read
        end
      when "data.tar.gz" then
        tar = entry.read
      end
    end

    s = StringIO.new

    package.gzip_to s do |io|
      io.write spec.to_yaml
    end

    metadata_sha256 = OpenSSL::Digest::SHA256.hexdigest s.string
    metadata_sha512 = OpenSSL::Digest::SHA512.hexdigest s.string

    expected = {
      "SHA512" => {
        "metadata.gz" => metadata_sha512,
        "data.tar.gz" => OpenSSL::Digest::SHA512.hexdigest(tar),
      },
      "SHA256" => {
        "metadata.gz" => metadata_sha256,
        "data.tar.gz" => OpenSSL::Digest::SHA256.hexdigest(tar),
      },
    }

    assert_equal expected, load_yaml(checksums)
  end

  def test_build_gzip_os_code
    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]

    FileUtils.mkdir "lib"
    File.write "lib/code.rb", "# lib/code.rb"

    package = Gem::Package.new spec.file_name
    package.spec = spec
    package.build

    os_codes = {}

    File.open spec.file_name, "rb" do |io|
      Gem::Package::TarReader.new(io).each_entry do |entry|
        os_codes[entry.full_name] = entry.read.getbyte(9)
      end
    end

    expected = {
      "metadata.gz" => Zlib::OS_UNIX,
      "data.tar.gz" => Zlib::OS_UNIX,
      "checksums.yaml.gz" => Zlib::OS_UNIX,
    }

    assert_equal expected, os_codes
  end

  def test_gzip_os_code_io
    windows = "\x1F\x8B\x08\x00\x00\x00\x00\x00\x02\x0Bdeflated".b
    unix = "\x1F\x8B\x08\x00\x00\x00\x00\x00\x02\x03deflated".b

    [[windows], windows.chars].each do |chunks|
      out = StringIO.new "".b
      io = Gem::Package::GzipOSCodeIO.new out

      chunks.each {|chunk| io.write chunk }

      assert_equal unix, out.string
    end
  end

  def test_build_time_uses_source_date_epoch
    epoch = ENV["SOURCE_DATE_EPOCH"]
    ENV["SOURCE_DATE_EPOCH"] = "123456789"

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]
    spec.date = Time.at 0
    spec.rubygems_version = Gem::Version.new "0"

    package = Gem::Package.new spec.file_name

    assert_equal Time.at(ENV["SOURCE_DATE_EPOCH"].to_i).utc, package.build_time
  ensure
    ENV["SOURCE_DATE_EPOCH"] = epoch
  end

  def test_build_time_without_source_date_epoch
    epoch = ENV["SOURCE_DATE_EPOCH"]
    ENV["SOURCE_DATE_EPOCH"] = nil

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]
    spec.rubygems_version = Gem::Version.new "0"

    package = Gem::Package.new spec.file_name

    assert_kind_of Time, package.build_time

    build_time = package.build_time.to_i

    assert_equal Gem.source_date_epoch.to_i, build_time
  ensure
    ENV["SOURCE_DATE_EPOCH"] = epoch
  end

  def test_add_files
    spec = Gem::Specification.new
    spec.files = %w[lib/code.rb lib/empty]

    FileUtils.mkdir_p "lib/empty"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    File.open "lib/extra.rb", "w" do |io|
      io.write "# lib/extra.rb"
    end

    package = Gem::Package.new "bogus.gem"
    package.spec = spec

    tar = util_tar do |tar_io|
      package.add_files tar_io
    end

    tar.rewind

    files = []

    Gem::Package::TarReader.new tar do |tar_io|
      tar_io.each_entry do |entry|
        files << entry.full_name
      end
    end

    assert_equal %w[lib/code.rb], files
  end

  def test_add_files_symlink
    unless symlink_supported?
      omit("symlink - developer mode must be enabled on Windows")
    end
    spec = Gem::Specification.new
    spec.files = %w[lib/code.rb lib/code_sym.rb lib/code_sym2.rb]

    FileUtils.mkdir_p "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    # NOTE: 'code.rb' is correct, because it's relative to lib/code_sym.rb
    File.symlink("code.rb", "lib/code_sym.rb")
    File.symlink("../lib/code.rb", "lib/code_sym2.rb")

    package = Gem::Package.new "bogus.gem"
    package.spec = spec

    tar = util_tar do |tar_io|
      package.add_files tar_io
    end

    tar.rewind

    files = []
    symlinks = []

    Gem::Package::TarReader.new tar do |tar_io|
      tar_io.each_entry do |entry|
        if entry.symlink?
          symlinks << { entry.full_name => entry.header.linkname }
        else
          files << entry.full_name
        end
      end
    end

    assert_equal %w[lib/code.rb], files
    assert_equal [{ "lib/code_sym.rb" => "code.rb" }, { "lib/code_sym2.rb" => "../lib/code.rb" }], symlinks
  end

  def test_content_addressable_build_creates_content_addressed_file
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    built_file = Gem::Package.build(spec, content_addressable: true)

    assert_path_not_exist spec.file_name
    assert_path_exist built_file
    assert_match(/\Aplatformed-1-[0-9a-f]{8}\.gem\z/, built_file)
  end

  def test_content_addressable_build_preserves_derived_metadata
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    built_file = Gem::Package.build(spec, content_addressable: true)

    loaded_spec = Gem::Package.new(built_file).spec
    assert_equal "platformed", loaded_spec.name
    assert_equal Gem::Version.new("1"), loaded_spec.version
    assert_equal Gem::Platform.new("arm64-darwin"), loaded_spec.platform
    assert_equal Gem::Requirement.new("~> 3.4.0"), loaded_spec.required_ruby_version
    assert_equal Gem::Requirement.new(Gem::Package::MINIMUM_RUBYGEMS_VERSION), loaded_spec.required_rubygems_version
    assert_equal "3.4", loaded_spec.ruby_abi
  end

  def test_required_rubygems_version_is_set_for_content_addressable_build_if_default
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    assert_equal Gem::Requirement.default, spec.required_rubygems_version

    Gem::Package.build(spec, content_addressable: true)

    assert_equal Gem::Requirement.new(">= 4.1.0.a"), spec.required_rubygems_version
  end

  def test_required_rubygems_version_untouched_when_floor_already_satisfied
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")
    spec.required_rubygems_version = Gem::Requirement.new(">= 4.2")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    ui = Gem::MockGemUi.new
    built_file = use_ui ui do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_equal Gem::Requirement.new(">= 4.2"), spec.required_rubygems_version
    assert_equal Gem::Requirement.new(">= 4.2"), Gem::Package.new(built_file).spec.required_rubygems_version
    refute_match "required_rubygems_version was changed", ui.error
  end

  def test_required_rubygems_version_weaker_lower_bound_is_raised_to_floor_with_warning
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")
    spec.required_rubygems_version = Gem::Requirement.new(">= 3.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    ui = Gem::MockGemUi.new
    built_file = use_ui ui do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_equal Gem::Requirement.new(">= 4.1.0.a"), spec.required_rubygems_version
    assert_equal Gem::Requirement.new(">= 4.1.0.a"), Gem::Package.new(built_file).spec.required_rubygems_version

    assert_match "required_rubygems_version was changed from \">= 3.0\" to \">= 4.1.0.a\"", ui.error
  end

  def test_required_rubygems_version_upper_bound_above_minimum_is_preserved
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")
    spec.required_rubygems_version = Gem::Requirement.new("< 5.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    ui = Gem::MockGemUi.new
    use_ui ui do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_equal Gem::Requirement.new(["< 5.0", ">= 4.1.0.a"]), spec.required_rubygems_version
    assert_match "required_rubygems_version was changed from \"< 5.0\" to \">= 4.1.0.a, < 5.0\"", ui.error
  end

  def test_raise_if_required_rubygems_version_conflicts_with_content_addressing
    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    conflicting_requirements = [
      "~> 3.5",
      "< 4.0",
      "<= 4.0.9",
      "= 3.5.9",
      "~> 4.0.0",
      "< 4.1.0.a",
    ]

    conflicting_requirements.each do |conflicting|
      spec = Gem::Specification.new "platformed", "1"
      spec.summary = "platformed"
      spec.authors = "platformed"
      spec.files = ["lib/code.rb"]
      spec.platform = "arm64-darwin"
      spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")
      spec.required_rubygems_version = Gem::Requirement.new(conflicting)

      e = assert_raise ArgumentError do
        Gem::Package.build(spec, content_addressable: true)
      end

      assert_match "Cannot build gem for Ruby ABI 3.4 because required_rubygems_version is set to #{Gem::Requirement.new(conflicting)}", e.message
      assert_match "excludes RubyGems >= 4.1.0.a", e.message
      assert_equal Gem::Requirement.new(conflicting), spec.required_rubygems_version
      assert_empty Dir["platformed-1-*.gem"]
    end
  end

  def test_required_rubygems_version_is_not_duplicated_if_already_present
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")
    spec.required_rubygems_version = Gem::Requirement.new(Gem::Package::MINIMUM_RUBYGEMS_VERSION)

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    Gem::Package.build(spec, content_addressable: true)

    assert_equal [">= 4.1.0.a"], spec.required_rubygems_version.as_list
  end

  def test_required_rubygems_version_is_not_modified_if_build_fails
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    assert_raise Gem::InvalidSpecificationException do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_equal Gem::Requirement.default, spec.required_rubygems_version
  end

  def test_required_ruby_version_unchanged_after_successful_matching_build
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    original_rrv = spec.required_ruby_version

    Gem::Package.build(spec, content_addressable: true)

    assert_equal original_rrv, spec.required_ruby_version
    assert_equal Gem::Requirement.new("~> 3.4.0"), spec.required_ruby_version
  end

  def test_default_build_does_not_create_content_addressed_file
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    built_file = Gem::Package.build(spec)

    assert_path_exist built_file
    assert_equal("platformed-1-arm64-darwin.gem", built_file)
    assert_equal Gem::Requirement.default, spec.required_rubygems_version
    assert_equal Gem::Requirement.default, Gem::Package.new(built_file).spec.required_rubygems_version
  end

  def test_required_ruby_version_is_not_modified_if_build_fails
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    # missing authors makes validation during the build raise
    assert_raise Gem::InvalidSpecificationException do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_equal Gem::Requirement.new("~> 3.4.0"), spec.required_ruby_version
  end

  def test_raise_if_required_ruby_version_is_ineligible_for_content_addressing
    spec = Gem::Specification.new "platformed", "1"
    spec.summary = "platformed"
    spec.authors = "platformed"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new(">= 3.4")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    e = assert_raise ArgumentError do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_match "Cannot build a content-addressable gem because required_ruby_version is set to >= 3.4", e.message
    assert_match "Please set required_ruby_version to \"~> X.Y.0\"", e.message
    assert_equal Gem::Requirement.new(">= 3.4"), spec.required_ruby_version
  end

  def test_raise_if_spec_is_non_platformed_but_content_addressable_is_requested
    spec = Gem::Specification.new "non-platformed", "1"
    spec.summary = "non-platformed"
    spec.authors = "non-platformed"
    spec.files = ["lib/code.rb"]
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    e = assert_raise ArgumentError do
      Gem::Package.build(spec, content_addressable: true)
    end

    assert_match "no platform or a Ruby platform has been set", e.message
  end

  def test_explicit_output_keeps_requested_filename
    spec = Gem::Specification.new "explicit", "1"
    spec.summary = "explicit"
    spec.authors = "explicit"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.new("~> 3.4.0")

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    built_file = Gem::Package.build(spec, false, false, "explicit-output.gem")

    assert_path_exist built_file
    assert_equal("explicit-output.gem", built_file)
  end

  def test_explicit_output_and_content_addressable_raises
    spec = Gem::Specification.new "explicit", "1"
    spec.summary = "explicit"
    spec.authors = "explicit"
    spec.files = ["lib/code.rb"]
    spec.platform = "arm64-darwin"
    spec.required_ruby_version = Gem::Requirement.default

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    e = assert_raise ArgumentError do
      Gem::Package.build(spec, false, false, "explicit-output.gem", content_addressable: true)
    end

    assert_match "Cannot specify an output file name for a content-addressable gem", e.message
    assert_equal Gem::Requirement.default, spec.required_ruby_version
    assert_path_not_exist "explicit-output.gem"
  end

  def test_build
    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]
    spec.rubygems_version = :junk

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    package.build

    assert_equal Gem::VERSION, spec.rubygems_version
    assert_path_exist spec.file_name

    reader = Gem::Package.new spec.file_name
    assert_equal spec, reader.spec

    assert_equal %w[metadata.gz data.tar.gz checksums.yaml.gz],
                 reader.files

    assert_equal %w[lib/code.rb], reader.contents
  end

  def test_build_auto_signed
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    FileUtils.mkdir_p File.join(Gem.user_home, ".gem")

    private_key_path = File.join Gem.user_home, ".gem", "gem-private_key.pem"
    Gem::Security.write_private_key PRIVATE_KEY, private_key_path

    public_cert_path = File.join Gem.user_home, ".gem", "gem-public_cert.pem"
    FileUtils.cp PUBLIC_CERT_FILE, public_cert_path

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    package.build

    assert_equal Gem::VERSION, spec.rubygems_version
    assert_path_exist spec.file_name

    reader = Gem::Package.new spec.file_name
    assert reader.verify

    assert_equal [PUBLIC_CERT.to_pem], reader.spec.cert_chain

    assert_equal %w[metadata.gz metadata.gz.sig
                    data.tar.gz data.tar.gz.sig
                    checksums.yaml.gz checksums.yaml.gz.sig],
                 reader.files

    assert_equal %w[lib/code.rb], reader.contents
  end

  def test_build_auto_signed_encrypted_key
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    FileUtils.mkdir_p File.join(Gem.user_home, ".gem")

    private_key_path = File.join Gem.user_home, ".gem", "gem-private_key.pem"
    FileUtils.cp ENCRYPTED_PRIVATE_KEY_FILE, private_key_path

    public_cert_path = File.join Gem.user_home, ".gem", "gem-public_cert.pem"
    Gem::Security.write_certificate PUBLIC_CERT, public_cert_path

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    package.build

    assert_equal Gem::VERSION, spec.rubygems_version
    assert_path_exist spec.file_name

    reader = Gem::Package.new spec.file_name
    assert reader.verify

    assert_equal [PUBLIC_CERT.to_pem], reader.spec.cert_chain

    assert_equal %w[metadata.gz metadata.gz.sig
                    data.tar.gz data.tar.gz.sig
                    checksums.yaml.gz checksums.yaml.gz.sig],
                 reader.files

    assert_equal %w[lib/code.rb], reader.contents
  end

  def test_build_invalid
    spec = Gem::Specification.new "build", "1"

    package = Gem::Package.new spec.file_name
    package.spec = spec

    e = assert_raise Gem::InvalidSpecificationException do
      package.build
    end

    assert_equal "missing value for attribute summary", e.message
  end

  def test_build_invalid_arguments
    spec = Gem::Specification.new "build", "1"

    package = Gem::Package.new spec.file_name
    package.spec = spec

    e = assert_raise ArgumentError do
      package.build true, true
    end

    assert_equal "skip_validation = true and strict_validation = true are incompatible", e.message
  end

  def test_build_signed
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]
    spec.cert_chain = [PUBLIC_CERT.to_pem]
    spec.signing_key = PRIVATE_KEY

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    package.build

    assert_equal Gem::VERSION, spec.rubygems_version
    assert_path_exist spec.file_name

    reader = Gem::Package.new spec.file_name
    assert reader.verify

    assert_equal spec, reader.spec

    assert_equal %w[metadata.gz metadata.gz.sig
                    data.tar.gz data.tar.gz.sig
                    checksums.yaml.gz checksums.yaml.gz.sig],
                 reader.files

    assert_equal %w[lib/code.rb], reader.contents
  end

  def test_build_signed_encrypted_key
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    spec = Gem::Specification.new "build", "1"
    spec.summary = "build"
    spec.authors = "build"
    spec.files = ["lib/code.rb"]
    spec.cert_chain = [PUBLIC_CERT.to_pem]
    spec.signing_key = ENCRYPTED_PRIVATE_KEY

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    package.build

    assert_equal Gem::VERSION, spec.rubygems_version
    assert_path_exist spec.file_name

    reader = Gem::Package.new spec.file_name
    assert reader.verify

    assert_equal spec, reader.spec

    assert_equal %w[metadata.gz metadata.gz.sig
                    data.tar.gz data.tar.gz.sig
                    checksums.yaml.gz checksums.yaml.gz.sig],
                 reader.files

    assert_equal %w[lib/code.rb], reader.contents
  end

  def test_build_modified_platform
    spec = quick_gem "a", "1" do |s|
      s.files = %w[lib/code.rb]
      s.platform = Gem::Platform.new "x86_64-linux"
    end

    spec.platform = Gem::Platform.new "java"

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    package.build

    assert_path_exist spec.file_name

    reader = Gem::Package.new spec.file_name
    assert reader.verify

    assert_equal spec, reader.spec
  end

  def test_raw_spec
    data_tgz = util_tar_gz {}

    gem = util_tar do |tar|
      tar.add_file "data.tar.gz", 0o644 do |io|
        io.write data_tgz.string
      end

      tar.add_file "metadata.gz", 0o644 do |io|
        Zlib::GzipWriter.wrap io do |gzio|
          gzio.write @spec.to_yaml
        end
      end
    end

    gem_path = "#{@destination}/test.gem"

    File.open gem_path, "wb" do |io|
      io.write gem.string
    end

    spec, metadata = Gem::Package.raw_spec(gem_path)

    assert_equal @spec, spec
    assert_match @spec.to_yaml, metadata.force_encoding("UTF-8")
  end

  def test_raw_spec_reads_metadata_with_limit
    metadata = @spec.to_yaml.b

    { "metadata" => metadata, "metadata.gz" => Gem::Util.gzip(metadata) }.each do |name, content|
      gem = util_tar do |tar|
        tar.add_file "checksums.yaml.gz", 0o644 do |io|
          io.write Gem::Util.gzip("--- {}\n")
        end

        tar.add_file "data.tar.gz", 0o644 do |io|
          io.write util_tar_gz {}.string
        end
      end

      header = Gem::Package::TarHeader.new name: name, mode: 0o644, size: 600_000_000, prefix: ""
      gem_path = "#{@destination}/test.gem"
      File.binwrite gem_path, gem.string.b.delete_suffix("\0" * 1024) + header.to_s + content

      lengths = []
      new_entry = Gem::Package::TarReader::Entry.method(:new)
      recording_entry = lambda do |*args|
        new_entry.call(*args).tap do |entry|
          entry.define_singleton_method(:read) do |maxlen = nil|
            lengths << maxlen
            super(maxlen)
          end
        end
      end

      raw = Gem::Package::TarReader::Entry.stub :new, recording_entry do
        Gem::Package.raw_spec(gem_path)
      end

      assert_equal [@spec, metadata], raw
      refute_includes lengths, nil, "#{name} was read without a limit"
    end
  end

  def test_contents
    package = Gem::Package.new @gem

    assert_equal %w[lib/code.rb], package.contents
  end

  def test_extract_files
    package = Gem::Package.new @gem

    package.extract_files @destination

    extracted = File.join @destination, "lib/code.rb"
    assert_path_exist extracted

    mask = 0o100666 & ~File.umask

    assert_equal mask.to_s(8), File.stat(extracted).mode.to_s(8) unless
      Gem.win_platform?
  end

  def test_extract_files_empty
    data_tgz = util_tar_gz {}

    gem = util_tar do |tar|
      tar.add_file "data.tar.gz", 0o644 do |io|
        io.write data_tgz.string
      end

      tar.add_file "metadata.gz", 0o644 do |io|
        Zlib::GzipWriter.wrap io do |gzio|
          gzio.write @spec.to_yaml
        end
      end
    end

    File.open "empty.gem", "wb" do |io|
      io.write gem.string
    end

    package = Gem::Package.new "empty.gem"

    package.extract_files @destination

    assert_path_exist @destination
  end

  def test_extract_file_permissions
    pend "chmod not supported" if Gem.win_platform?

    gem_with_long_permissions = File.expand_path("packages/Bluebie-legs-0.6.2.gem", __dir__)

    package = Gem::Package.new gem_with_long_permissions

    package.extract_files @destination

    filepath = File.join @destination, "README.rdoc"
    assert_path_exist filepath

    assert_equal 0o100444, File.stat(filepath).mode
  end

  def test_extract_tar_gz_special_mode_bits
    pend "chmod not supported" if Gem.win_platform?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir    "lib", 0o7755
      tar.add_file "lib/foo.rb", 0o7644 do |io|
        io.write "hi"
      end
      tar.add_file "bin/foo", 0o7755 do |io|
        io.write "hi"
      end
    end

    package.extract_tar_gz tgz_io, @destination

    dirpath = File.join @destination, "lib"
    mode = 0o40755 & ~File.umask
    assert_equal mode.to_s(8), File.stat(dirpath).mode.to_s(8)

    filepath = File.join @destination, "lib/foo.rb"
    mode = 0o100644 & ~File.umask
    assert_equal mode.to_s(8), File.stat(filepath).mode.to_s(8)

    filepath = File.join @destination, "bin/foo"
    mode = 0o100755 & ~File.umask
    assert_equal mode.to_s(8), File.stat(filepath).mode.to_s(8)
  end

  def test_extract_tar_gz_directory_mode_respects_umask
    pend "chmod not supported" if Gem.win_platform?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir "lib", 0o777
    end

    umask = File.umask(0o022)
    begin
      package.extract_tar_gz tgz_io, @destination
    ensure
      File.umask(umask)
    end

    dirpath = File.join @destination, "lib"
    assert_equal 0o40755.to_s(8), File.stat(dirpath).mode.to_s(8)
  end

  def test_extract_tar_gz_non_ascii_name_into_binary_destination
    pend "Windows paths are not BINARY" if Gem.win_platform?
    pend "JRuby cannot open a non-ASCII path given as a BINARY string" if RUBY_ENGINE == "jruby"

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "错误.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    # What a non-ASCII path from ENV or ARGV is without a UTF-8 locale.
    destination = File.join(@destination, "♥")
    FileUtils.mkdir_p destination

    package.extract_tar_gz tgz_io, destination.b

    assert_path_exist File.join(destination, "错误.rb")
  end

  def test_extract_tar_gz_absolute
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "/absolute.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    e = assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    assert_equal("installing into parent path /absolute.rb of " \
                 "#{@destination} is not allowed", e.message)
  end

  def test_extract_tar_gz_symlink_relative_path
    package = Gem::Package.new @gem
    package.verify

    tgz_io = util_tar_gz do |tar|
      tar.add_file "relative.rb", 0o644 do |io|
        io.write "hi"
      end

      tar.mkdir       "lib", 0o755
      tar.add_symlink "lib/foo.rb", "../relative.rb", 0o644
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "lib/foo.rb"
    assert_path_exist extracted
    if symlink_supported?
      assert_equal "../relative.rb",
                   File.readlink(extracted)
    end
    assert_equal "hi",
                 File.read(extracted),
                 "should read file content either by following symlink or on Windows by reading copy"
  end

  def test_extract_tar_gz_symlink_directory
    package = Gem::Package.new @gem
    package.verify

    tgz_io = util_tar_gz do |tar|
      tar.add_symlink "link", "lib/orig", 0o644
      tar.mkdir       "lib", 0o755
      tar.mkdir       "lib/orig", 0o755
      tar.add_file    "lib/orig/file.rb", 0o644 do |io|
        io.write "ok"
      end
    end

    package.extract_tar_gz tgz_io, @destination
    extracted = File.join @destination, "link/file.rb"
    assert_path_exist extracted
    if symlink_supported?
      assert_equal "lib/orig",
                   File.readlink(File.dirname(extracted))
    end
    assert_equal "ok",
                 File.read(extracted)
  end

  def test_extract_tar_gz_rejects_preexisting_symlink_escape
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "lib/owned.txt", 0o644 do |io|
        io.write "poc-content"
      end
    end

    escape_dir = File.join(@tempdir, "escape")
    FileUtils.mkdir_p escape_dir

    FileUtils.rm_rf File.join(@destination, "lib")
    File.symlink escape_dir, File.join(@destination, "lib")

    escaped = File.join(escape_dir, "owned.txt")

    assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    refute File.exist?(escaped), "must not write outside extraction root via symlink"
  end

  def test_extract_tar_gz_rejects_preexisting_symlink_escape_without_creating_directory
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir "lib/sub", 0o755
    end

    escape_dir = File.join(@tempdir, "escape")
    FileUtils.mkdir_p escape_dir

    FileUtils.rm_rf File.join(@destination, "lib")
    File.symlink escape_dir, File.join(@destination, "lib")

    assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    assert_path_not_exist File.join(escape_dir, "sub")
  end

  def test_extract_tar_gz_rejects_preexisting_leaf_symlink
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "owned.txt", 0o644 do |io|
        io.write "poc-content"
      end
    end

    victim = File.join(@tempdir, "outside.txt")
    File.write victim, "original"

    File.symlink victim, File.join(@destination, "owned.txt")

    assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    assert_equal "original", File.read(victim),
                 "must not write outside extraction root via leaf symlink"
  end

  def test_extract_tar_gz_rejects_preexisting_dangling_leaf_symlink
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "owned.txt", 0o644 do |io|
        io.write "poc-content"
      end
    end

    victim = File.join(@tempdir, "outside.txt")

    File.symlink victim, File.join(@destination, "owned.txt")

    assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    refute File.exist?(victim),
           "must not create a file outside extraction root via leaf symlink"
  end

  def test_extract_symlink_into_symlink_dir
    omit "Symlinks not supported or not enabled" unless symlink_supported?
    package = Gem::Package.new @gem
    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "lib", 0o755
      tar.add_symlink "lib/link", "./inside.rb", 0o644
      tar.add_file    "lib/inside.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    destination_subdir = File.join @destination, "subdir"
    FileUtils.mkdir_p destination_subdir

    destination_linkdir = File.join @destination, "linkdir"
    File.symlink(destination_subdir, destination_linkdir)

    package.extract_tar_gz tgz_io, destination_linkdir

    extracted = File.join destination_subdir, "lib/link"
    assert_path_exist extracted
    assert_equal "./inside.rb",
                 File.readlink(extracted)
    assert_equal "hi",
                 File.read(extracted)
  end

  def test_extract_tar_gz_symlink_broken_relative_path
    package = Gem::Package.new @gem
    package.verify

    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "lib", 0o755
      tar.add_symlink "lib/foo.rb", "../broken.rb", 0o644
    end

    ui = Gem::MockGemUi.new

    use_ui ui do
      package.extract_tar_gz tgz_io, @destination
    end

    assert_equal "WARNING:  a-2 ships with a dangling symlink named lib/foo.rb pointing to missing ../broken.rb file. Ignoring\n", ui.error

    extracted = File.join @destination, "lib/foo.rb"
    assert_path_not_exist extracted
  end

  def test_extract_tar_gz_symlink_broken_relative_path_without_spec
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "lib", 0o755
      tar.add_symlink "lib/foo.rb", "../broken.rb", 0o644
    end

    ui = Gem::MockGemUi.new

    use_ui ui do
      package.extract_tar_gz tgz_io, @destination
    end

    assert_equal "WARNING:  unknown ships with a dangling symlink named lib/foo.rb pointing to missing ../broken.rb file. Ignoring\n", ui.error
  end

  def test_extract_symlink_parent
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "lib",               0o755
      tar.add_symlink "lib/link", "../..", 0o644
      tar.add_file    "lib/link/outside.txt", 0o644 do |io|
        io.write "hi"
      end
    end

    # Extract into a subdirectory of @destination; if this test fails it writes
    # a file outside destination_subdir, but we want the file to remain inside
    # @destination so it will be cleaned up.
    destination_subdir = File.join @destination, "subdir"
    FileUtils.mkdir_p destination_subdir

    e = assert_raise(Gem::Package::SymlinkError) do
      package.extract_tar_gz tgz_io, destination_subdir
    end

    assert_equal("installing symlink 'lib/link' pointing to parent path #{@destination} of " \
                "#{destination_subdir} is not allowed", e.message)

    assert_path_not_exist File.join(@destination, "outside.txt")
    assert_path_not_exist File.join(destination_subdir, "lib/link")
  end

  def test_extract_symlink_parent_absolute_path
    package = Gem::Package.new @gem

    # Extract into a subdirectory of @destination; if this test fails it writes
    # a file outside destination_subdir, but we want the file to remain inside
    # @destination so it will be cleaned up.
    destination_subdir = File.join @destination, "subdir"
    FileUtils.mkdir_p destination_subdir

    pend "TMPDIR seems too long to add it as symlink into tar" if destination_subdir.size > 90

    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "lib", 0o755
      tar.add_symlink "lib/link", File.join(destination_subdir, ".."), 0o644
      tar.add_file    "lib/link/outside.txt", 0o644 do |io|
        io.write "hi"
      end
    end

    e = assert_raise(Gem::Package::SymlinkError) do
      package.extract_tar_gz tgz_io, destination_subdir
    end

    assert_equal("installing symlink 'lib/link' pointing to parent path #{@destination} of " \
                "#{destination_subdir} is not allowed", e.message)

    assert_path_not_exist File.join(@destination, "outside.txt")
    assert_path_not_exist File.join(destination_subdir, "lib/link")
  end

  def test_extract_symlink_parent_through_another_symlink
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "d1/d2/d3/d4/d5", 0o755
      tar.add_file    "d1/target_name", 0o644 do |io|
        io.write "inside"
      end
      tar.add_symlink "d1/d2/d3/d4/d5/s1", "../../../..", 0o644
      tar.add_symlink "d1/d2/d3/d4/d5/s2", "s1/../../../../../target_name", 0o644
    end

    destination_subdir = File.join @destination, "a/b/c/unpack"
    FileUtils.mkdir_p destination_subdir
    outside = File.join @destination, "target_name"
    File.write outside, "outside"

    e = assert_raise(Gem::Package::SymlinkError) do
      package.extract_tar_gz tgz_io, destination_subdir
    end

    assert_equal("installing symlink 'd1/d2/d3/d4/d5/s2' pointing to parent path #{File.realpath(outside)} of " \
                "#{File.realpath(destination_subdir)} is not allowed", e.message)

    assert_path_not_exist File.join(destination_subdir, "d1/d2/d3/d4/d5/s2")
  end

  def test_extract_tar_gz_symlink_through_another_symlink
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir       "lib/sub", 0o755
      tar.add_file    "lib/file.rb", 0o644 do |io|
        io.write "hi"
      end
      tar.add_symlink "lib/sub/up", "..", 0o644
      tar.add_symlink "lib/sub/foo.rb", "up/file.rb", 0o644
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "lib/sub/foo.rb"
    assert_equal "up/file.rb", File.readlink(extracted)
    assert_equal "hi", File.read(extracted)
  end

  def test_extract_tar_gz_checks_symlink_parent_before_creating_it
    omit "Symlinks not supported or not enabled" unless symlink_supported?

    package = Gem::Package.new @gem

    destination_subdir = File.join @destination, "subdir"
    outside = File.join @destination, "outside"
    FileUtils.mkdir_p [destination_subdir, outside]

    link_target = File.join File.realpath(destination_subdir), "file.rb"
    pend "TMPDIR seems too long to add it as symlink into tar" if link_target.size > 100

    tgz_io = util_tar_gz do |tar|
      tar.add_symlink "lib/link", link_target, 0o644
      tar.add_file    "file.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    lib = File.join destination_subdir, "lib"
    package.define_singleton_method(:verbose) do |path|
      next unless path == link_target
      File.rename lib, "#{lib}.old"
      File.symlink outside, lib
    end

    e = assert_raise(Gem::Package::PathError) do
      package.extract_tar_gz tgz_io, destination_subdir
    end

    assert_equal("installing into parent path #{File.realpath(outside)} of " \
                 "#{File.realpath(destination_subdir)} is not allowed", e.message)
    assert_empty Dir.children(outside)
  end

  def test_extract_symlink_parent_doesnt_delete_user_dir
    package = Gem::Package.new @gem

    # Extract into a subdirectory of @destination; if this test fails it writes
    # a file outside destination_subdir, but we want the file to remain inside
    # @destination so it will be cleaned up.
    destination_subdir = File.join @destination, "subdir"
    FileUtils.mkdir_p destination_subdir

    destination_user_dir = File.join @destination, "user"
    destination_user_subdir = File.join destination_user_dir, "dir"
    FileUtils.mkdir_p destination_user_subdir

    pend "TMPDIR seems too long to add it as symlink into tar" if destination_user_dir.size > 90

    tgz_io = util_tar_gz do |tar|
      tar.add_symlink "link", destination_user_dir, 16_877
      tar.add_symlink "link/dir", ".", 16_877
    end

    e = assert_raise(Gem::Package::SymlinkError) do
      package.extract_tar_gz tgz_io, destination_subdir
    end

    assert_equal("installing symlink 'link' pointing to parent path #{destination_user_dir} of " \
                "#{destination_subdir} is not allowed", e.message)

    assert_path_exist destination_user_subdir
    assert_path_not_exist File.join(destination_subdir, "link/dir")
    assert_path_not_exist File.join(destination_subdir, "link")
  end

  def test_extract_tar_gz_directory
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.mkdir    "lib",        0o755
      tar.add_file "lib/foo.rb", 0o644 do |io|
        io.write "hi"
      end
      tar.mkdir    "lib/foo", 0o755
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "lib/foo.rb"
    assert_path_exist extracted

    extracted = File.join @destination, "lib/foo"
    assert_path_exist extracted
  end

  def test_extract_tar_gz_dot_slash
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "./dot_slash.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "dot_slash.rb"
    assert_path_exist extracted
  end

  def test_extract_tar_gz_dot_file
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file ".dot_file.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, ".dot_file.rb"
    assert_path_exist extracted
  end

  if Gem.win_platform?
    def test_extract_tar_gz_case_insensitive
      package = Gem::Package.new @gem

      tgz_io = util_tar_gz do |tar|
        tar.add_file "foo/file.rb", 0o644 do |io|
          io.write "hi"
        end
      end

      package.extract_tar_gz tgz_io, @destination.upcase

      extracted = File.join @destination, "foo/file.rb"
      assert_path_exist extracted
    end
  end

  # The following tests exercise install_location's path resolution and
  # traversal protection through the real extraction path (extract_tar_gz)
  # rather than calling the private helper directly. The absolute-path case is
  # already covered by test_extract_tar_gz_absolute.

  def test_extract_tar_gz_basic_file
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "file.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "file.rb"
    assert_path_exist extracted
    assert_equal "hi", File.read(extracted)
  end

  def test_extract_tar_gz_collapses_parent_dots
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "foo/../bar/file.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "bar", "file.rb"
    assert_path_exist extracted
    assert_equal "hi", File.read(extracted)
    assert_path_not_exist File.join(@destination, "foo")
  end

  def test_extract_tar_gz_collapses_extra_slash
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "foo//file.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    package.extract_tar_gz tgz_io, @destination

    extracted = File.join @destination, "foo", "file.rb"
    assert_path_exist extracted
    assert_equal "hi", File.read(extracted)
  end

  def test_extract_tar_gz_rejects_relative_escape
    package = Gem::Package.new @gem

    tgz_io = util_tar_gz do |tar|
      tar.add_file "../relative.rb", 0o644 do |io|
        io.write "hi"
      end
    end

    e = assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    parent = File.expand_path File.join @destination, "../relative.rb"

    assert_equal("installing into parent path #{parent} of " \
                 "#{@destination} is not allowed", e.message)
    assert_path_not_exist parent
  end

  def test_extract_tar_gz_rejects_suffix_escape
    package = Gem::Package.new @gem

    filename = "../#{File.basename(@destination)}suffix.rb"

    tgz_io = util_tar_gz do |tar|
      tar.add_file filename, 0o644 do |io|
        io.write "hi"
      end
    end

    e = assert_raise Gem::Package::PathError do
      package.extract_tar_gz tgz_io, @destination
    end

    parent = File.expand_path File.join @destination, filename

    assert_equal("installing into parent path #{parent} of " \
                 "#{@destination} is not allowed", e.message)
    assert_path_not_exist parent
  end

  def test_load_spec_from_metadata
    entry = StringIO.new Gem::Util.gzip @spec.to_yaml
    def entry.full_name
      "metadata.gz"
    end

    package = Gem::Package.new "nonexistent.gem"

    spec = package.load_spec_from_metadata entry

    assert_equal @spec, spec
  end

  def test_load_spec_from_metadata_with_legacy_encodings
    {
      "Based on Mauricio Fern\u00E1ndez's implementation" => Encoding::ISO_8859_1,
      "\u65E5\u672C\u8A9E" => Encoding::EUC_JP,
    }.each do |description, encoding|
      @spec.description = description
      metadata = @spec.to_yaml.encode encoding
      entry = StringIO.new Gem::Util.gzip metadata
      def entry.full_name
        "metadata.gz"
      end

      package = Gem::Package.new "nonexistent.gem"
      spec = package.load_spec_from_metadata entry

      assert_equal @spec, spec
      assert_equal description.encode(encoding).b, spec.description.b
    end
  end

  def test_verify
    package = Gem::Package.new @gem

    package.verify

    assert_equal @spec, package.spec
    assert_equal %w[checksums.yaml.gz data.tar.gz metadata.gz],
                 package.files.sort
  end

  def test_verify_checksum_bad
    data_tgz = util_tar_gz do |tar|
      tar.add_file "lib/code.rb", 0o444 do |io|
        io.write "# lib/code.rb"
      end
    end

    data_tgz = data_tgz.string

    gem = util_tar do |tar|
      metadata_gz = Gem::Util.gzip @spec.to_yaml

      tar.add_file "metadata.gz", 0o444 do |io|
        io.write metadata_gz
      end

      tar.add_file "data.tar.gz", 0o444 do |io|
        io.write data_tgz
      end

      bogus_checksums = {
        "SHA1" => {
          "data.tar.gz" => "bogus",
          "metadata.gz" => "bogus",
        },
      }
      tar.add_file "checksums.yaml.gz", 0o444 do |io|
        Zlib::GzipWriter.wrap io do |gz_io|
          if Gem.use_psych?
            gz_io.write Psych.dump(bogus_checksums)
          else
            gz_io.write Gem::YAMLSerializer.dump(bogus_checksums)
          end
        end
      end
    end

    File.open "mismatch.gem", "wb" do |io|
      io.write gem.string
    end

    package = Gem::Package.new "mismatch.gem"

    e = assert_raise Gem::Package::FormatError do
      package.verify
    end

    assert_equal "SHA1 checksum mismatch for data.tar.gz in mismatch.gem",
                 e.message
  end

  def test_verify_checksum_missing
    data_tgz = util_tar_gz do |tar|
      tar.add_file "lib/code.rb", 0o444 do |io|
        io.write "# lib/code.rb"
      end
    end

    data_tgz = data_tgz.string

    gem = util_tar do |tar|
      metadata_gz = Gem::Util.gzip @spec.to_yaml

      tar.add_file "metadata.gz", 0o444 do |io|
        io.write metadata_gz
      end

      digest = OpenSSL::Digest::SHA1.new
      digest << metadata_gz

      checksums = {
        "SHA1" => {
          "metadata.gz" => digest.hexdigest,
        },
      }

      tar.add_file "checksums.yaml.gz", 0o444 do |io|
        Zlib::GzipWriter.wrap io do |gz_io|
          if Gem.use_psych?
            gz_io.write Psych.dump(checksums)
          else
            gz_io.write Gem::YAMLSerializer.dump(checksums)
          end
        end
      end

      tar.add_file "data.tar.gz", 0o444 do |io|
        io.write data_tgz
      end
    end

    File.open "data_checksum_missing.gem", "wb" do |io|
      io.write gem.string
    end

    package = Gem::Package.new "data_checksum_missing.gem"

    assert package.verify
  end

  def test_verify_corrupt
    pend "jruby strips the null byte and does not think it's corrupt" if Gem.java_platform?
    tf = Tempfile.open "corrupt" do |io|
      data = Gem::Util.gzip "a" * 10
      io.write \
        tar_file_header("metadata.gz", "\000x", 0o644, data.length, Time.now)
      io.write data
      io.rewind

      package = Gem::Package.new io.path

      e = assert_raise Gem::Package::FormatError do
        package.verify
      end

      assert_equal "tar is corrupt, name contains null byte in #{io.path}",
                   e.message
      io
    end
    tf.close!
  end

  def test_verify_corrupt_tar_metadata_entry
    gem = tar_file_header("metadata.gz", "", 0, 999, Time.now)

    File.open "corrupt.gem", "wb" do |io|
      io.write gem
    end

    package = Gem::Package.new "corrupt.gem"

    e = nil
    out_err = capture_output do
      e = assert_raise Gem::Package::FormatError do
        package.verify
      end
    end

    assert_match(/(EOFError|end of file reached) in corrupt.gem/i, e.message)
    assert_equal(["", "Exception while verifying corrupt.gem\n"], out_err)
  end

  def test_verify_corrupt_tar_checksums_entry
    gem = tar_file_header("checksums.yaml.gz", "", 0, 100, Time.now)

    File.open "corrupt.gem", "wb" do |io|
      io.write gem
    end

    package = Gem::Package.new "corrupt.gem"

    e = assert_raise Gem::Package::FormatError do
      package.verify
    end

    assert_equal "not in gzip format in corrupt.gem", e.message
  end

  def test_verify_corrupt_tar_data_entry
    gem = tar_file_header("data.tar.gz", "", 0, 100, Time.now)

    File.open "corrupt.gem", "wb" do |io|
      io.write gem
    end

    package = Gem::Package.new "corrupt.gem"

    e = nil
    out_err = capture_output do
      e = assert_raise Gem::Package::FormatError do
        package.verify
      end
    end

    assert_match(/(EOFError|end of file reached) in corrupt.gem/i, e.message)
    assert_equal(["", "Exception while verifying corrupt.gem\n"], out_err)
  end

  def test_corrupt_data_tar_gz
    data_tgz = util_gzip tar_file_header("lib/code.rb", "", 0, 100, Time.now)
    metadata_gz = util_gzip @spec.to_yaml

    gem = util_tar do |tar|
      tar.add_file "data.tar.gz", 0o444 do |io|
        io.write data_tgz
      end

      tar.add_file "metadata.gz", 0o644 do |io|
        io.write metadata_gz
      end
    end

    File.open "corrupt.gem", "wb" do |io|
      io.write gem.string
    end

    package = Gem::Package.new "corrupt.gem"

    e = assert_raise Gem::Package::FormatError do
      package.contents
    end

    assert_match(/(EOFError|end of file reached) in corrupt.gem/i, e.message)

    e = assert_raise Gem::Package::FormatError do
      package.extract_files @destination
    end

    assert_match(/(EOFError|end of file reached) in corrupt.gem/i, e.message)
  end

  def test_verify_empty
    FileUtils.touch "empty.gem"

    package = Gem::Package.new "empty.gem"

    e = assert_raise Gem::Package::FormatError do
      package.verify
    end

    assert_equal "package metadata is missing in empty.gem", e.message
  end

  def test_verify_nonexistent
    package = Gem::Package.new "nonexistent.gem"

    e = assert_raise Gem::Package::FormatError do
      package.verify
    end

    assert_match(/^No such file or directory/, e.message)
    assert_match(/nonexistent.gem$/,           e.message)
  end

  def test_verify_duplicate_file
    FileUtils.mkdir_p "lib"
    FileUtils.touch "lib/code.rb"

    build = Gem::Package.new @gem
    build.spec = @spec
    build.setup_signer
    File.open @gem, "wb" do |gem_io|
      Gem::Package::TarWriter.new gem_io do |gem|
        build.add_metadata gem
        build.add_contents gem

        gem.add_file_simple "a.sig", 0o444, 0
        gem.add_file_simple "a.sig", 0o444, 0
      end
    end

    package = Gem::Package.new @gem

    e = assert_raise Gem::Security::Exception do
      package.verify
    end

    assert_equal 'duplicate files in the package: ("a.sig")', e.message
  end

  def test_verify_security_policy
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    package = Gem::Package.new @gem
    package.security_policy = Gem::Security::HighSecurity

    e = assert_raise Gem::Security::Exception do
      package.verify
    end

    assert_equal "unsigned gems are not allowed by the High Security policy",
                 e.message

    refute package.instance_variable_get(:@spec), "@spec must not be loaded"
    assert_empty package.instance_variable_get(:@files), "@files must empty"
  end

  def test_verify_security_policy_low_security
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    @spec.cert_chain = [PUBLIC_CERT.to_pem]
    @spec.signing_key = PRIVATE_KEY

    FileUtils.mkdir_p "lib"
    FileUtils.touch "lib/code.rb"

    build = Gem::Package.new @gem
    build.spec = @spec

    build.build

    package = Gem::Package.new @gem
    package.security_policy = Gem::Security::LowSecurity

    assert package.verify
  end

  def test_verify_security_policy_checksum_missing
    pend "openssl is missing" unless Gem::HAVE_OPENSSL

    @spec.cert_chain = [PUBLIC_CERT.to_pem]
    @spec.signing_key = PRIVATE_KEY

    build = Gem::Package.new @gem
    build.spec = @spec
    build.setup_signer

    FileUtils.mkdir "lib"
    FileUtils.touch "lib/code.rb"

    File.open @gem, "wb" do |gem_io|
      Gem::Package::TarWriter.new gem_io do |gem|
        build.add_metadata gem
        build.add_contents gem

        # write bogus data.tar.gz to foil signature
        bogus_data = Gem::Util.gzip "hello"
        fake_signer = Class.new do
          def digest_name
            "SHA512"
          end

          def digest_algorithm
            OpenSSL::Digest(:SHA512).new
          end

          def key
            "key"
          end

          def sign(*)
            "fake_sig"
          end
        end
        gem.add_file_signed "data2.tar.gz", 0o444, fake_signer.new do |io|
          io.write bogus_data
        end

        # pre rubygems 2.0 gems do not add checksums
      end
    end

    Gem::Security.trust_dir.trust_cert PUBLIC_CERT

    package = Gem::Package.new @gem
    package.security_policy = Gem::Security::HighSecurity

    e = assert_raise Gem::Security::Exception do
      package.verify
    end

    assert_equal "invalid signature", e.message

    refute package.instance_variable_get(:@spec), "@spec must not be loaded"
    assert_empty package.instance_variable_get(:@files), "@files must empty"
  end

  def test_verify_truncate
    File.open "bad.gem", "wb" do |io|
      io.write File.read(@gem, 1024) # don't care about newlines
    end

    package = Gem::Package.new "bad.gem"

    e = assert_raise Gem::Package::FormatError do
      package.verify
    end

    assert_equal "package content (data.tar.gz) is missing in bad.gem",
                 e.message
  end

  # end #verify tests

  def test_missing_metadata
    invalid_metadata = ["metadataxgz", "foobar\nmetadata", "metadata\nfoobar"]
    invalid_metadata.each do |fname|
      tar = StringIO.new

      Gem::Package::TarWriter.new(tar) do |gem_tar|
        gem_tar.add_file fname, 0o444 do |io|
          gz_io = Zlib::GzipWriter.new io, Zlib::BEST_COMPRESSION
          gz_io.write "bad metadata"
          gz_io.close
        end
      end

      tar.rewind

      package = Gem::Package.new(Gem::Package::IOSource.new(tar))
      assert_raise Gem::Package::FormatError do
        package.verify
      end
    end
  end

  def test_spec
    package = Gem::Package.new @gem

    assert_equal @spec, package.spec
  end

  def test_gem_attr
    package = Gem::Package.new(@gem)
    assert_equal(@gem, package.gem.path)
  end

  def test_spec_from_io
    # This functionality is used by rubygems.org to extract spec data from an
    # uploaded gem before it is written to storage.
    io = StringIO.new Gem.read_binary @gem
    package = Gem::Package.new io

    assert_equal @spec, package.spec
  end

  def test_spec_from_io_raises_gem_error_for_io_not_at_start
    io = StringIO.new Gem.read_binary @gem
    io.read(1)
    assert_raise(Gem::Package::Error) do
      Gem::Package.new io
    end
  end

  def test_contents_from_io
    io = StringIO.new Gem.read_binary @gem
    package = Gem::Package.new io

    assert_equal %w[lib/code.rb], package.contents
  end

  def test_invalid_windows_filename
    package = Gem::Package.new @gem

    if Gem.win_platform?
      assert package.invalid_windows_filename?("spec/internal/:memory")
      assert package.invalid_windows_filename?("file:name.rb")
      assert package.invalid_windows_filename?("file<name.rb")
      assert package.invalid_windows_filename?('file"name.rb')
    end
  end

  def test_invalid_file_name_error_message
    error = Gem::Package::InvalidWindowsFileNameError.new("spec/internal/:memory", "crono-2.0.1")
    assert_kind_of Gem::InstallError, error
    assert_match(%r{The gem contains a file 'spec/internal/:memory'}, error.message)
    assert_match(/characters in its name that are not allowed on Windows/, error.message)
    assert_match(/This is a problem with the 'crono-2.0.1' gem, not Rubygems/, error.message)
    assert_match(/Please report this issue to the gem author/, error.message)
  end

  def test_extract_tar_gz_invalid_filename
    pend "Windows filename validation only applies on Windows" unless Gem.win_platform?

    package = Gem::Package.new @gem
    package.verify

    tgz_io = util_tar_gz do |tar|
      tar.add_file "spec/internal/:memory", 0o644 do |io|
        io.write "test content"
      end
    end

    e = assert_raise Gem::Package::InvalidWindowsFileNameError do
      package.extract_tar_gz tgz_io, @destination
    end

    assert_match(%r{The gem contains a file 'spec/internal/:memory'}, e.message)
    assert_match(/characters in its name that are not allowed on Windows/, e.message)
    assert_match(/This is a problem with the 'a-2' gem, not Rubygems/, e.message)
  end

  def test_build_warns_on_invalid_windows_filename
    pend "Windows filename validation only applies on non-Windows" if Gem.win_platform?

    spec = Gem::Specification.new "test_gem", "1.0"
    spec.summary = "test"
    spec.authors = "test"
    spec.files = ["lib/code.rb", "lib/file:name.rb"]

    FileUtils.mkdir "lib"

    File.open "lib/code.rb", "w" do |io|
      io.write "# lib/code.rb"
    end

    File.open "lib/file:name.rb", "w" do |io|
      io.write "# lib/file:name.rb"
    end

    package = Gem::Package.new spec.file_name
    package.spec = spec

    ui = Gem::MockGemUi.new
    use_ui ui do
      package.build
    end

    assert_match(%r{filename 'lib/file:name\.rb' contains characters that are invalid on Windows}, ui.error)
    assert_match(/This gem may fail to install on Windows/, ui.error)
    assert_path_exist spec.file_name
  end
end
