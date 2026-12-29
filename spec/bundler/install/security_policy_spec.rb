# frozen_string_literal: true

require "rubygems/security"
require Spec::Path.rubygems_test_dir.join("pem_utilities")

Bundler::TestCase.describe "bundle install with unsigned gems" do
  before do
    gemfile <<-G
      source "https://gems.security"
      gem "myrack"
      gem "signed_gem"
    G
  end

  context "with an RSA signed gem" do
    before do
      build_security_repo
    end

    it "works after you try to deploy without a lock" do
      bundle "install --deployment", raise_on_error: false
      bundle :install
      expect(the_bundle).to include_gems "myrack 1.0", "signed_gem 1.0"
    end

    it "fails when given invalid security policy" do
      bundle "install --trust-policy=InvalidPolicyName", raise_on_error: false
      expect(err).to include("RubyGems doesn't know about trust policy")
    end

    it "fails with High Security setting due to presence of unsigned gem" do
      bundle "install --trust-policy=HighSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "fails with Medium Security setting due to presence of unsigned gem" do
      bundle "install --trust-policy=MediumSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "succeeds with no policy" do
      bundle "install"
    end
  end

  context "with an ML-DSA signed gem", :ml_dsa do
    before do
      build_security_repo signing_key: Gem::PEMUtilities::ML_DSA_65_PRIVATE_KEY_FILE,
                          cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE
    end

    it "works after you try to deploy without a lock" do
      bundle "install --deployment", raise_on_error: false
      bundle :install
      expect(the_bundle).to include_gems "myrack 1.0", "signed_gem 1.0"
    end

    it "fails when given invalid security policy" do
      bundle "install --trust-policy=InvalidPolicyName", raise_on_error: false
      expect(err).to include("RubyGems doesn't know about trust policy")
    end

    it "fails with High Security setting due to presence of unsigned gem" do
      bundle "install --trust-policy=HighSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "fails with Medium Security setting due to presence of unsigned gem" do
      bundle "install --trust-policy=MediumSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "succeeds with no policy" do
      bundle "install"
    end
  end
end

Bundler::TestCase.describe "bundle install with signed gems and no CA" do
  before do
    gemfile <<-G
      source "https://gems.security"
      gem "signed_gem"
    G
  end

  context "with an RSA signed gem" do
    before do
      build_security_repo
    end

    it "fails with High Security setting, gem is self-signed" do
      bundle "install --trust-policy=HighSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "fails with Medium Security setting, gem is self-signed" do
      bundle "install --trust-policy=MediumSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "succeeds with Low Security setting, low security accepts self signed gem" do
      bundle "install --trust-policy=LowSecurity"
      expect(the_bundle).to include_gems "signed_gem 1.0"
    end

    it "succeeds with no policy" do
      bundle "install"
      expect(the_bundle).to include_gems "signed_gem 1.0"
    end
  end

  context "with an ML-DSA signed gem", :ml_dsa do
    before do
      build_security_repo signing_key: Gem::PEMUtilities::ML_DSA_65_PRIVATE_KEY_FILE,
                          cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE
    end

    it "fails with High Security setting, gem is self-signed" do
      bundle "install --trust-policy=HighSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "fails with Medium Security setting, gem is self-signed" do
      bundle "install --trust-policy=MediumSecurity", raise_on_error: false
      expect(err).to include("security policy didn't allow")
    end

    it "succeeds with Low Security setting, low security accepts self signed gem" do
      bundle "install --trust-policy=LowSecurity"
      expect(the_bundle).to include_gems "signed_gem 1.0"
    end

    it "succeeds with no policy" do
      bundle "install"
      expect(the_bundle).to include_gems "signed_gem 1.0"
    end
  end
end

Bundler::TestCase.describe "bundle install with signed gems and a trusted CA" do
  before do
    gemfile <<-G
      source "https://gems.security"
      gem "signed_gem"
    G
  end

  it "succeeds with High Security setting for an RSA signed gem" do
    build_security_repo
    trust_cert Gem::PEMUtilities::PUBLIC_CERT_FILE

    bundle "install --trust-policy=HighSecurity"
    expect(the_bundle).to include_gems "signed_gem 1.0"
  end

  it "succeeds with High Security setting for an ML-DSA signed gem", :ml_dsa do
    build_security_repo signing_key: Gem::PEMUtilities::ML_DSA_65_PRIVATE_KEY_FILE,
                        cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE
    trust_cert Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE

    bundle "install --trust-policy=HighSecurity"
    expect(the_bundle).to include_gems "signed_gem 1.0"
  end

  # ML-DSA signed gem support landed in RubyGems 4.1.0, which is needed for the
  # expected error message.
  # https://github.com/ruby/rubygems/commit/8135567fdb5a15679e3dfd080f7695058c401957
  it "fails for an ML-DSA signed gem when OpenSSL does not support ML-DSA", :no_ml_dsa, rubygems: ">= 4.1.0.a" do
    # Sign with RSA but point the cert chain at the ML-DSA certificate, so the
    # gem can be built here while the ML-DSA key stays unloadable. Verification
    # at build time is bypassed, matching the way the gem reaches a client whose
    # OpenSSL cannot load the ML-DSA certificate.
    stub!(Gem::Security::SigningPolicy, :verify, true)
    build_security_repo signing_key: Gem::PEMUtilities::PRIVATE_KEY_FILE,
                        cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE

    bundle "install --trust-policy=HighSecurity", raise_on_error: false
    expect(err).to match(/certificate verification failed: .+ ML-DSA requires OpenSSL >= 3\.5/)
  end
end
