# frozen_string_literal: true

require "rubygems/security"
require Spec::Path.rubygems_test_dir.join("pem_utilities")

RSpec.describe "bundle update with signed gems and a trusted CA" do
  before do
    # bundle update has no --trust-policy switch, so set it via config, read
    # by both bundle install and bundle update.
    bundle_config "trust-policy HighSecurity"
    gemfile <<-G
      source "https://gems.security"
      gem "signed_gem"
    G
  end

  it "succeeds with High Security setting for an RSA signed gem" do
    build_security_repo
    trust_cert Gem::PEMUtilities::PUBLIC_CERT_FILE

    bundle :install
    expect(the_bundle).to include_gems "signed_gem 1.0"

    update_repo(security_repo) do
      build_signed_gem "signed_gem", "2.0"
    end

    bundle "update signed_gem"
    expect(the_bundle).to include_gems "signed_gem 2.0"
  end

  it "succeeds with High Security setting for an ML-DSA signed gem", :ml_dsa do
    build_security_repo signing_key: Gem::PEMUtilities::ML_DSA_65_PRIVATE_KEY_FILE,
                        cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE
    trust_cert Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE

    bundle :install
    expect(the_bundle).to include_gems "signed_gem 1.0"

    update_repo(security_repo) do
      build_signed_gem "signed_gem", "2.0",
                       signing_key: Gem::PEMUtilities::ML_DSA_65_PRIVATE_KEY_FILE,
                       cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE
    end

    bundle "update signed_gem"
    expect(the_bundle).to include_gems "signed_gem 2.0"
  end

  # ML-DSA signed gem support landed in RubyGems 4.1.0, which is needed for the
  # expected error message.
  # https://github.com/ruby/rubygems/commit/8135567fdb5a15679e3dfd080f7695058c401957
  it "fails for an ML-DSA signed gem when OpenSSL does not support ML-DSA", :no_ml_dsa, rubygems: ">= 4.1.0.a" do
    build_security_repo
    trust_cert Gem::PEMUtilities::PUBLIC_CERT_FILE

    bundle :install
    expect(the_bundle).to include_gems "signed_gem 1.0"

    # Sign with RSA but point the cert chain at the ML-DSA certificate, so the
    # update can be built here while the ML-DSA key stays unloadable. Verification
    # at build time is bypassed, matching the way the gem reaches a client whose
    # OpenSSL cannot load the ML-DSA certificate.
    allow(Gem::Security::SigningPolicy).to receive(:verify).and_return(true)
    update_repo(security_repo) do
      build_signed_gem "signed_gem", "2.0",
                       signing_key: Gem::PEMUtilities::PRIVATE_KEY_FILE,
                       cert_chain: Gem::PEMUtilities::ML_DSA_65_PUBLIC_CERT_FILE
    end

    bundle "update signed_gem", raise_on_error: false
    expect(err).to match(/certificate verification failed: .+ ML-DSA requires OpenSSL >= 3\.5/)
  end
end
