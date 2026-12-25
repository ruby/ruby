# frozen_string_literal: true

require_relative "helper"
require "rubygems/commands/cert_command"

unless Gem::HAVE_OPENSSL
  warn "Skipping `gem cert` tests.  openssl not found."
end

if Gem.java_platform?
  warn "Skipping `gem cert` tests on jruby."
end

class TestGemCommandsCertCommand < Gem::TestCase
  ML_DSA_TRUST_POLICY_NOTE = "INFO:  Installing gems signed with this key " \
                             "under a trust policy (-P) needs RubyGems 4.1 " \
                             "or later and OpenSSL 3.5 or later."

  def setup
    super

    @cmd = Gem::Commands::CertCommand.new

    @trust_dir = Gem::Security.trust_dir
  end

  def test_certificates_matching
    @trust_dir.trust_cert PUBLIC_CERT
    @trust_dir.trust_cert ALTERNATE_CERT

    matches = @cmd.certificates_matching ""

    # HACK: OpenSSL::X509::Certificate#== is Object#==, so do this the hard way
    match = matches.next
    assert_equal ALTERNATE_CERT.to_pem, match.first.to_pem
    assert_equal @trust_dir.cert_path(ALTERNATE_CERT), match.last

    match = matches.next
    assert_equal PUBLIC_CERT.to_pem, match.first.to_pem
    assert_equal @trust_dir.cert_path(PUBLIC_CERT), match.last

    assert_raise StopIteration do
      matches.next
    end
  end

  def test_certificates_matching_filter
    @trust_dir.trust_cert PUBLIC_CERT
    @trust_dir.trust_cert ALTERNATE_CERT

    matches = @cmd.certificates_matching "alternate"

    match = matches.next
    assert_equal ALTERNATE_CERT.to_pem, match.first.to_pem
    assert_equal @trust_dir.cert_path(ALTERNATE_CERT), match.last

    assert_raise StopIteration do
      matches.next
    end
  end

  def test_execute_add
    @cmd.handle_options %W[--add #{PUBLIC_CERT_FILE}]

    use_ui @ui do
      @cmd.execute
    end

    cert_path = @trust_dir.cert_path PUBLIC_CERT

    assert_path_exist cert_path

    assert_equal "Added '/CN=nobody/DC=example'\n", @ui.output
    assert_empty @ui.error
  end

  def test_execute_add_twice
    @cmd.handle_options %W[
      --add #{PUBLIC_CERT_FILE}
      --add #{ALTERNATE_CERT_FILE}
    ]

    use_ui @ui do
      @cmd.execute
    end

    expected = <<-EXPECTED
Added '/CN=nobody/DC=example'
Added '/CN=alternate/DC=example'
    EXPECTED

    assert_equal expected, @ui.output
    assert_empty @ui.error
  end

  def test_execute_build
    omit_unless_support_ml_dsa_key
    omit_unless_support_ml_dsa_cert

    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      @cmd.execute
    end

    output = @build_ui.output.squeeze("\n").split "\n"

    assert_equal "Passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Please repeat the passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift
    assert_equal "Private Key: #{File.join @tempdir, "gem-private_key.pem"}",
                 output.shift

    assert_equal "Don't forget to move the key file to somewhere private!",
                 output.shift
    assert_equal ML_DSA_TRUST_POLICY_NOTE, output.shift

    assert_empty output
    assert_empty @build_ui.error

    assert_path_exist File.join(@tempdir, "gem-private_key.pem")

    cert_path = File.join(@tempdir, "gem-public_cert.pem")
    assert_path_exist cert_path
    cert = OpenSSL::X509::Certificate.new(File.read(cert_path))
    assert_equal "ML-DSA-65",
                 Gem::PQCUtilities.key_algorithm_name(cert.public_key)
  end

  def test_execute_build_without_default_key_algorithm_support
    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    create_key = Gem::Security.method(:create_key)
    unsupported = lambda do |algorithm|
      raise Gem::Security::Exception, "#{algorithm} is unsupported." if
        algorithm == Gem::Security::DEFAULT_KEY_ALGORITHM
      create_key.call(algorithm)
    end

    Gem::Security.stub(:create_key, unsupported) do
      use_ui @build_ui do
        @cmd.execute
      end
    end

    assert_equal "WARNING:  #{Gem::Security::DEFAULT_KEY_ALGORITHM} is " \
                 "unsupported. Falling back to " \
                 "#{Gem::Security::DEFAULT_FALLBACK_KEY_ALGORITHM}. " \
                 "Use --key-algorithm to choose the algorithm.\n",
                 @build_ui.error

    assert_path_exist File.join(@tempdir, "gem-private_key.pem")

    cert_path = File.join(@tempdir, "gem-public_cert.pem")
    assert_path_exist cert_path
    cert = OpenSSL::X509::Certificate.new(File.read(cert_path))
    assert cert.public_key.is_a? OpenSSL::PKey::RSA
  end

  def test_execute_build_key_algorithm_rsa_key
    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com --key-algorithm rsa]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      @cmd.execute
    end

    output = @build_ui.output.squeeze("\n").split "\n"

    assert_equal "Passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Please repeat the passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift
    assert_equal "Private Key: #{File.join @tempdir, "gem-private_key.pem"}",
                 output.shift

    assert_equal "Don't forget to move the key file to somewhere private!",
                 output.shift

    assert_empty output
    assert_empty @build_ui.error

    assert_path_exist File.join(@tempdir, "gem-private_key.pem")

    cert_path = File.join(@tempdir, "gem-public_cert.pem")
    assert_path_exist cert_path
    cert = OpenSSL::X509::Certificate.new(File.read(cert_path))
    assert cert.public_key.is_a? OpenSSL::PKey::RSA
  end

  def test_execute_build_key_algorithm_ec_key
    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com --key-algorithm ec]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      @cmd.execute
    end

    output = @build_ui.output.squeeze("\n").split "\n"

    assert_equal "Passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Please repeat the passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift
    assert_equal "Private Key: #{File.join @tempdir, "gem-private_key.pem"}",
                 output.shift

    assert_equal "Don't forget to move the key file to somewhere private!",
                 output.shift

    assert_empty output
    assert_empty @build_ui.error

    assert_path_exist File.join(@tempdir, "gem-private_key.pem")

    cert_path = File.join(@tempdir, "gem-public_cert.pem")
    assert_path_exist cert_path
    cert = OpenSSL::X509::Certificate.new(File.read(cert_path))
    assert cert.public_key.is_a? OpenSSL::PKey::EC
  end

  def test_execute_build_key_algorithm_ml_dsa_65_key
    omit_unless_support_ml_dsa_key
    omit_unless_support_ml_dsa_cert

    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com --key-algorithm ml-dsa-65]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      @cmd.execute
    end

    output = @build_ui.output.squeeze("\n").split "\n"

    assert_equal "Passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Please repeat the passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift
    assert_equal "Private Key: #{File.join @tempdir, "gem-private_key.pem"}",
                 output.shift

    assert_equal "Don't forget to move the key file to somewhere private!",
                 output.shift
    assert_equal ML_DSA_TRUST_POLICY_NOTE, output.shift

    assert_empty output
    assert_empty @build_ui.error

    assert_path_exist File.join(@tempdir, "gem-private_key.pem")

    cert_path = File.join(@tempdir, "gem-public_cert.pem")
    assert_path_exist cert_path
    cert = OpenSSL::X509::Certificate.new(File.read(cert_path))
    assert cert.public_key.is_a? OpenSSL::PKey::PKey
    assert_equal "ML-DSA-65",
                 Gem::PQCUtilities.key_algorithm_name(cert.public_key)
  end

  def test_execute_build_key_algorithm_ml_dsa_65_key_without_ml_dsa_support
    omit_if_support_ml_dsa_key

    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com --key-algorithm ml-dsa-65]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      e = assert_raise Gem::Security::Exception do
        @cmd.execute
      end

      assert_match(
        /^ML-DSA-65 key generation failed: ML-DSA-65 requires OpenSSL >= 3\.5/,
        e.message
      )
    end
  end

  def test_execute_build_key_algorithm_ml_dsa_65_key_without_cert_support
    omit_unless_support_ml_dsa_key
    omit_if_support_ml_dsa_cert

    passphrase = "Foo bar"

    @cmd.handle_options %W[--build nobody@example.com --key-algorithm ml-dsa-65]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      e = assert_raise Gem::Security::Exception do
        @cmd.execute
      end

      assert_match(/^certificate signing failed:/, e.message)
    end

    assert_path_not_exist File.join(@tempdir, "gem-private_key.pem")
    assert_path_not_exist File.join(@tempdir, "gem-public_cert.pem")
  end

  def test_execute_build_bad_email_address
    passphrase = "Foo bar"
    email = "nobody@"

    @cmd.handle_options %W[--build #{email}]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      e = assert_raise Gem::CommandLineError do
        @cmd.execute
      end

      assert_equal "Invalid email address #{email}",
        e.message

      assert_path_not_exist File.join(@tempdir, "gem-private_key.pem")
      assert_path_not_exist File.join(@tempdir, "gem-public_cert.pem")
    end
  end

  def test_execute_build_expiration_days
    passphrase = "Foo bar"

    @cmd.handle_options %W[
      --build nobody@example.com
      --key-algorithm rsa
      --days 26
    ]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase}"

    use_ui @build_ui do
      @cmd.execute
    end

    output = @build_ui.output.squeeze("\n").split "\n"

    assert_equal "Passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Please repeat the passphrase for your Private Key:  ",
                 output.shift
    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift
    assert_equal "Private Key: #{File.join @tempdir, "gem-private_key.pem"}",
                 output.shift

    assert_equal "Don't forget to move the key file to somewhere private!",
                 output.shift

    assert_empty output
    assert_empty @build_ui.error

    assert_path_exist File.join(@tempdir, "gem-private_key.pem")
    assert_path_exist File.join(@tempdir, "gem-public_cert.pem")

    pem = File.read("#{@tempdir}/gem-public_cert.pem")
    cert = OpenSSL::X509::Certificate.new(pem)

    test = (cert.not_after - cert.not_before).to_i / (24 * 60 * 60)
    assert_equal(test, 26)
  end

  def test_execute_build_bad_passphrase_confirmation
    passphrase = "Foo bar"
    passphrase_confirmation = "Fu bar"

    @cmd.handle_options %W[--build nobody@example.com]

    @build_ui = Gem::MockGemUi.new "#{passphrase}\n#{passphrase_confirmation}"

    use_ui @build_ui do
      e = assert_raise Gem::CommandLineError do
        @cmd.execute
      end

      output = @build_ui.output.squeeze("\n").split "\n"

      assert_equal "Passphrase for your Private Key:  ",
                   output.shift
      assert_equal "Please repeat the passphrase for your Private Key:  ",
                   output.shift

      assert_empty output

      assert_equal "Passphrase and passphrase confirmation don't match",
                   e.message
    end

    assert_path_not_exist File.join(@tempdir, "gem-private_key.pem")
    assert_path_not_exist File.join(@tempdir, "gem-public_cert.pem")
  end

  def test_execute_build_key
    @cmd.handle_options %W[
      --build nobody@example.com
      --private-key #{PRIVATE_KEY_FILE}
    ]

    use_ui @ui do
      @cmd.execute
    end

    output = @ui.output.split "\n"

    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift

    assert_empty output
    assert_empty @ui.error

    assert_path_exist File.join(@tempdir, "gem-public_cert.pem")
    assert_path_not_exist File.join(@tempdir, "gem-private_key.pem")
  end

  def test_execute_build_encrypted_key
    @cmd.handle_options %W[
      --build nobody@example.com
      --private-key #{ENCRYPTED_PRIVATE_KEY_FILE}
    ]

    use_ui @ui do
      @cmd.execute
    end

    output = @ui.output.split "\n"

    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift

    assert_empty output
    assert_empty @ui.error

    assert_path_exist File.join(@tempdir, "gem-public_cert.pem")
  end

  def test_execute_build_ec_key
    @cmd.handle_options %W[
      --build nobody@example.com
      --private-key #{EC_PRIVATE_KEY_FILE}
    ]

    use_ui @ui do
      @cmd.execute
    end

    output = @ui.output.split "\n"

    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift

    assert_empty output
    assert_empty @ui.error

    assert_path_exist File.join(@tempdir, "gem-public_cert.pem")
    assert_path_not_exist File.join(@tempdir, "gem-private_key.pem")
  end

  def test_execute_build_bad_key
    @cmd.handle_options %W[
      --build nobody@example.com
      --private-key #{PUBLIC_KEY_FILE}
    ]

    e = assert_raise Gem::Security::Exception do
      use_ui @ui do
        @cmd.execute
      end
    end

    assert_equal "incorrect signing key for signing", e.message
  end

  def test_execute_build_ml_dsa_65_key
    omit_unless_support_ml_dsa_cert

    @cmd.handle_options %W[
      --build nobody@example.com
      --private-key #{ML_DSA_65_PRIVATE_KEY_FILE}
    ]

    use_ui @ui do
      @cmd.execute
    end

    output = @ui.output.split "\n"

    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift

    assert_empty output
    assert_empty @ui.error

    assert_path_exist File.join(@tempdir, "gem-public_cert.pem")
    assert_path_not_exist File.join(@tempdir, "gem-private_key.pem")
  end

  def test_execute_build_encrypted_ml_dsa_65_key
    omit_unless_support_ml_dsa_cert

    @cmd.handle_options %W[
      --build nobody@example.com
      --private-key #{ML_DSA_65_ENCRYPTED_PRIVATE_KEY_FILE}
    ]

    use_ui @ui do
      @cmd.execute
    end

    output = @ui.output.split "\n"

    assert_equal "Certificate: #{File.join @tempdir, "gem-public_cert.pem"}",
                 output.shift

    assert_empty output
    assert_empty @ui.error

    assert_path_exist File.join(@tempdir, "gem-public_cert.pem")
  end

  def test_execute_certificate
    use_ui @ui do
      @cmd.handle_options %W[--certificate #{PUBLIC_CERT_FILE}]
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    assert_equal PUBLIC_CERT.to_pem, @cmd.options[:issuer_cert].to_pem
  end

  def test_execute_certificate_ml_dsa_65
    omit_unless_support_ml_dsa_key_load

    use_ui @ui do
      @cmd.handle_options %W[--certificate #{ML_DSA_65_PUBLIC_CERT_FILE}]
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    assert_equal ML_DSA_65_PUBLIC_CERT.to_pem, @cmd.options[:issuer_cert].to_pem
  end

  def test_execute_list
    @trust_dir.trust_cert PUBLIC_CERT
    @trust_dir.trust_cert ALTERNATE_CERT

    @cmd.handle_options %W[--list]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "/CN=alternate/DC=example\n/CN=nobody/DC=example\n",
                 @ui.output
    assert_empty @ui.error
  end

  def test_execute_list_filter
    @trust_dir.trust_cert PUBLIC_CERT
    @trust_dir.trust_cert ALTERNATE_CERT

    @cmd.handle_options %W[--list nobody]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "/CN=nobody/DC=example\n", @ui.output
    assert_empty @ui.error
  end

  def test_execute_private_key
    use_ui @ui do
      @cmd.send :handle_options, %W[--private-key #{PRIVATE_KEY_FILE}]
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    assert_equal PRIVATE_KEY.private_to_pem, @cmd.options[:key].private_to_pem
  end

  def test_execute_encrypted_private_key
    use_ui @ui do
      @cmd.send :handle_options, %W[--private-key #{ENCRYPTED_PRIVATE_KEY_FILE}]
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    assert_equal ENCRYPTED_PRIVATE_KEY.private_to_pem, @cmd.options[:key].private_to_pem
  end

  def test_execute_private_ml_dsa_65_key
    omit_unless_support_ml_dsa_key_load

    use_ui @ui do
      @cmd.send :handle_options, %W[--private-key #{ML_DSA_65_PRIVATE_KEY_FILE}]
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    assert_equal ML_DSA_65_PRIVATE_KEY.private_to_pem,
                 @cmd.options[:key].private_to_pem
  end

  def test_execute_private_ml_dsa_65_key_without_ml_dsa_support
    omit_if_support_ml_dsa_key_load

    use_ui @ui do
      e = assert_raise Gem::OptionParser::InvalidArgument do
        @cmd.send :handle_options, %W[--private-key #{ML_DSA_65_PRIVATE_KEY_FILE}]
      end

      assert_match(/invalid .+ key/, e.message)
    end
  end

  def test_execute_encrypted_private_ml_dsa_65_key
    omit_unless_support_ml_dsa_key_load

    use_ui @ui do
      @cmd.send :handle_options,
                %W[--private-key #{ML_DSA_65_ENCRYPTED_PRIVATE_KEY_FILE}]
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    assert_equal ML_DSA_65_ENCRYPTED_PRIVATE_KEY.private_to_pem,
                 @cmd.options[:key].private_to_pem
  end

  def test_execute_remove
    @trust_dir.trust_cert PUBLIC_CERT

    cert_path = @trust_dir.cert_path PUBLIC_CERT

    assert_path_exist cert_path

    @cmd.handle_options %W[--remove nobody]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "Removed '/CN=nobody/DC=example'\n", @ui.output
    assert_equal "", @ui.error

    assert_path_not_exist cert_path
  end

  def test_execute_remove_multiple
    @trust_dir.trust_cert PUBLIC_CERT
    @trust_dir.trust_cert ALTERNATE_CERT

    public_path = @trust_dir.cert_path PUBLIC_CERT
    alternate_path = @trust_dir.cert_path ALTERNATE_CERT

    assert_path_exist public_path
    assert_path_exist alternate_path

    @cmd.handle_options %W[--remove example]

    use_ui @ui do
      @cmd.execute
    end

    expected = <<-EXPECTED
Removed '/CN=alternate/DC=example'
Removed '/CN=nobody/DC=example'
    EXPECTED

    assert_equal expected, @ui.output
    assert_equal "", @ui.error

    assert_path_not_exist public_path
    assert_path_not_exist alternate_path
  end

  def test_execute_remove_twice
    @trust_dir.trust_cert PUBLIC_CERT
    @trust_dir.trust_cert ALTERNATE_CERT

    public_path = @trust_dir.cert_path PUBLIC_CERT
    alternate_path = @trust_dir.cert_path ALTERNATE_CERT

    assert_path_exist public_path
    assert_path_exist alternate_path

    @cmd.handle_options %W[--remove nobody --remove alternate]

    use_ui @ui do
      @cmd.execute
    end

    expected = <<-EXPECTED
Removed '/CN=nobody/DC=example'
Removed '/CN=alternate/DC=example'
    EXPECTED

    assert_equal expected, @ui.output
    assert_equal "", @ui.error

    assert_path_not_exist public_path
    assert_path_not_exist alternate_path
  end

  def test_execute_sign
    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    assert_equal "/CN=alternate/DC=example", ALTERNATE_CERT.issuer.to_s

    @cmd.handle_options %W[
      --private-key #{PRIVATE_KEY_FILE}
      --certificate #{PUBLIC_CERT_FILE}

      --sign #{path}
    ]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    cert = OpenSSL::X509::Certificate.new File.read path

    assert_equal "/CN=nobody/DC=example", cert.issuer.to_s

    mask = 0o100600 & ~File.umask

    assert_equal mask, File.stat(path).mode unless Gem.win_platform?
  end

  def test_execute_sign_encrypted_key
    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    assert_equal "/CN=alternate/DC=example", ALTERNATE_CERT.issuer.to_s

    @cmd.handle_options %W[
      --private-key #{ENCRYPTED_PRIVATE_KEY_FILE}
      --certificate #{PUBLIC_CERT_FILE}

      --sign #{path}
    ]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    cert = OpenSSL::X509::Certificate.new File.read path

    assert_equal "/CN=nobody/DC=example", cert.issuer.to_s

    mask = 0o100600 & ~File.umask

    assert_equal mask, File.stat(path).mode unless Gem.win_platform?
  end

  def test_execute_sign_default
    FileUtils.mkdir_p File.join Gem.user_home, ".gem"

    private_key_path = File.join Gem.user_home, ".gem", "gem-private_key.pem"
    Gem::Security.write_private_key PRIVATE_KEY, private_key_path

    public_cert_path = File.join Gem.user_home, ".gem", "gem-public_cert.pem"
    Gem::Security.write_certificate PUBLIC_CERT, public_cert_path

    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    assert_equal "/CN=alternate/DC=example", ALTERNATE_CERT.issuer.to_s

    @cmd.handle_options %W[--sign #{path}]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    cert = OpenSSL::X509::Certificate.new File.read path

    assert_equal "/CN=nobody/DC=example", cert.issuer.to_s

    mask = 0o100600 & ~File.umask

    assert_equal mask, File.stat(path).mode unless Gem.win_platform?
  end

  def test_execute_sign_default_encrypted_key
    FileUtils.mkdir_p File.join(Gem.user_home, ".gem")

    private_key_path = File.join Gem.user_home, ".gem", "gem-private_key.pem"
    Gem::Security.write_private_key ENCRYPTED_PRIVATE_KEY, private_key_path, 0o600, PRIVATE_KEY_PASSPHRASE

    public_cert_path = File.join Gem.user_home, ".gem", "gem-public_cert.pem"
    Gem::Security.write_certificate PUBLIC_CERT, public_cert_path

    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    assert_equal "/CN=alternate/DC=example", ALTERNATE_CERT.issuer.to_s

    @cmd.handle_options %W[--sign #{path}]

    use_ui @ui do
      @cmd.execute
    end

    assert_equal "", @ui.output
    assert_equal "", @ui.error

    cert = OpenSSL::X509::Certificate.new File.read path

    assert_equal "/CN=nobody/DC=example", cert.issuer.to_s

    mask = 0o100600 & ~File.umask

    assert_equal mask, File.stat(path).mode unless Gem.win_platform?
  end

  def test_execute_sign_no_cert
    FileUtils.mkdir_p File.join Gem.user_home, ".gem"

    private_key_path = File.join Gem.user_home, ".gem", "gem-private_key.pem"
    Gem::Security.write_private_key PRIVATE_KEY, private_key_path

    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    assert_equal "/CN=alternate/DC=example", ALTERNATE_CERT.issuer.to_s

    @cmd.handle_options %W[--sign #{path}]

    use_ui @ui do
      assert_raise Gem::MockGemUi::TermError do
        @cmd.execute
      end
    end

    assert_equal "", @ui.output

    expected = <<-EXPECTED
ERROR:  --certificate not specified and ~/.gem/gem-public_cert.pem does not exist
    EXPECTED

    assert_equal expected, @ui.error
  end

  def test_execute_sign_no_key
    FileUtils.mkdir_p File.join Gem.user_home, ".gem"

    public_cert_path = File.join Gem.user_home, ".gem", "gem-public_cert.pem"
    Gem::Security.write_certificate PUBLIC_CERT, public_cert_path

    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    assert_equal "/CN=alternate/DC=example", ALTERNATE_CERT.issuer.to_s

    @cmd.handle_options %W[--sign #{path}]

    use_ui @ui do
      assert_raise Gem::MockGemUi::TermError do
        @cmd.execute
      end
    end

    assert_equal "", @ui.output

    expected = <<-EXPECTED
ERROR:  --private-key not specified and ~/.gem/gem-private_key.pem does not exist
    EXPECTED

    assert_equal expected, @ui.error
  end

  def test_execute_sign_bad_key
    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate ALTERNATE_CERT, path, 0o600

    @cmd.handle_options %W[
      --private-key #{PUBLIC_KEY_FILE}
      --certificate #{PUBLIC_CERT_FILE}

      --sign #{path}
    ]

    e = assert_raise Gem::Security::Exception do
      use_ui @ui do
        @cmd.execute
      end
    end

    assert_equal "incorrect signing key for signing", e.message
  end

  def test_execute_re_sign
    gem_path = File.join Gem.user_home, ".gem"
    Dir.mkdir gem_path

    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate EXPIRED_CERT, path, 0o600

    assert_equal "/CN=nobody/DC=example", EXPIRED_CERT.issuer.to_s

    tmp_expired_cert_file = File.join(@tempdir, File.basename(EXPIRED_CERT_FILE))
    File.write(tmp_expired_cert_file, File.read(EXPIRED_CERT_FILE))

    @cmd.handle_options %W[
      --private-key #{PRIVATE_KEY_FILE}
      --certificate #{tmp_expired_cert_file}
      --re-sign
    ]

    use_ui @ui do
      @cmd.execute
    end

    expected_path = File.join(gem_path, "#{File.basename(tmp_expired_cert_file)}.expired")

    assert_include(@ui.output, "INFO:  Your certificate #{tmp_expired_cert_file} has been re-signed\n")
    assert_match(
      /INFO:  Your expired certificate will be located at: #{Regexp.quote(expected_path)}\.[0-9]+/,
      @ui.output
    )
    assert_equal "", @ui.error
  end

  def test_execute_re_sign_with_cert_expiration_length_days
    gem_path = File.join Gem.user_home, ".gem"
    Dir.mkdir gem_path

    path = File.join @tempdir, "cert.pem"
    Gem::Security.write_certificate EXPIRED_CERT, path, 0o600

    assert_equal "/CN=nobody/DC=example", EXPIRED_CERT.issuer.to_s

    tmp_expired_cert_file = File.join(@tempdir, File.basename(EXPIRED_CERT_FILE))
    File.write(tmp_expired_cert_file, File.read(EXPIRED_CERT_FILE))

    @cmd.handle_options %W[
      --private-key #{PRIVATE_KEY_FILE}
      --certificate #{tmp_expired_cert_file}
      --re-sign
    ]

    Gem.configuration.cert_expiration_length_days = 28

    use_ui @ui do
      @cmd.execute
    end

    re_signed_cert = OpenSSL::X509::Certificate.new(File.read(tmp_expired_cert_file))
    cert_days_to_expire = (re_signed_cert.not_after - re_signed_cert.not_before).to_i / (24 * 60 * 60)

    assert_equal(28, cert_days_to_expire)
    assert_equal "", @ui.error
  end

  def test_handle_options
    @cmd.handle_options %W[
      --add #{PUBLIC_CERT_FILE}
      --add #{ALTERNATE_CERT_FILE}

      --remove nobody
      --remove example

      --list
      --list example

      --build nobody@example
      --build other@example
    ]

    assert_equal [PUBLIC_CERT.to_pem, ALTERNATE_CERT.to_pem],
                 @cmd.options[:add].map(&:to_pem)

    assert_equal %w[nobody example], @cmd.options[:remove]

    assert_equal %w[nobody@example other@example],
                 @cmd.options[:build].map(&:to_s)

    assert_equal ["", "example"], @cmd.options[:list]
  end

  def test_handle_options_add_bad
    nonexistent = File.join @tempdir, "nonexistent"
    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[--add #{nonexistent}]
    end

    assert_equal "invalid argument: --add #{nonexistent}: does not exist",
                 e.message

    bad = File.join @tempdir, "bad"
    FileUtils.touch bad

    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[--add #{bad}]
    end

    assert_equal "invalid argument: --add #{bad}: invalid X509 certificate",
                 e.message
  end

  def test_handle_options_certificate
    nonexistent = File.join @tempdir, "nonexistent"
    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[--certificate #{nonexistent}]
    end

    assert_equal "invalid argument: --certificate #{nonexistent}: does not exist",
                 e.message

    bad = File.join @tempdir, "bad"
    FileUtils.touch bad

    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[--certificate #{bad}]
    end

    assert_equal "invalid argument: " \
                 "--certificate #{bad}: invalid X509 certificate",
                 e.message
  end

  def test_handle_options_key_bad
    nonexistent = File.join @tempdir, "nonexistent"
    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[--private-key #{nonexistent}]
    end

    assert_equal "invalid argument: " \
                 "--private-key #{nonexistent}: does not exist",
                 e.message

    bad = File.join @tempdir, "bad"
    FileUtils.touch bad

    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[--private-key #{bad}]
    end

    assert_equal "invalid argument: "\
                 "--private-key #{bad}: "\
                 "invalid RSA, DSA, EC, ML-DSA-44, ML-DSA-65, or ML-DSA-87 key",
                 e.message
  end

  def test_handle_options_sign
    @cmd.handle_options %W[
      --private-key #{ALTERNATE_KEY_FILE}
      --private-key #{PRIVATE_KEY_FILE}

      --certificate #{ALTERNATE_CERT_FILE}
      --certificate #{PUBLIC_CERT_FILE}

      --sign #{ALTERNATE_CERT_FILE}
      --sign #{CHILD_CERT_FILE}
    ]

    assert_equal PRIVATE_KEY.private_to_pem, @cmd.options[:key].private_to_pem
    assert_equal PUBLIC_CERT.to_pem, @cmd.options[:issuer_cert].to_pem

    assert_equal [ALTERNATE_CERT_FILE, CHILD_CERT_FILE], @cmd.options[:sign]
  end

  def test_handle_options_sign_encrypted_key
    @cmd.handle_options %W[
      --private-key #{ALTERNATE_KEY_FILE}
      --private-key #{ENCRYPTED_PRIVATE_KEY_FILE}

      --certificate #{ALTERNATE_CERT_FILE}
      --certificate #{PUBLIC_CERT_FILE}

      --sign #{ALTERNATE_CERT_FILE}
      --sign #{CHILD_CERT_FILE}
    ]

    assert_equal ENCRYPTED_PRIVATE_KEY.private_to_pem, @cmd.options[:key].private_to_pem
    assert_equal PUBLIC_CERT.to_pem, @cmd.options[:issuer_cert].to_pem

    assert_equal [ALTERNATE_CERT_FILE, CHILD_CERT_FILE], @cmd.options[:sign]
  end

  def test_handle_options_sign_nonexistent
    nonexistent = File.join @tempdir, "nonexistent"
    e = assert_raise Gem::OptionParser::InvalidArgument do
      @cmd.handle_options %W[
        --private-key #{ALTERNATE_KEY_FILE}

        --certificate #{ALTERNATE_CERT_FILE}

        --sign #{nonexistent}
      ]
    end

    assert_equal "invalid argument: --sign #{nonexistent}: does not exist",
                 e.message
  end
end if Gem::HAVE_OPENSSL && !Gem.java_platform?
