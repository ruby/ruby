# frozen_string_literal: true

require_relative "../support/path"

Bundler::TestCase.describe "bundle version" do
  if Spec::Path.git_repository?
    COMMIT_HASH = /[a-fA-F0-9]{7,}/
  else
    COMMIT_HASH = /unknown|[a-fA-F0-9]{7,}/
  end

  context "with -v" do
    it "outputs the version and virtual version if set" do
      bundle "-v"
      expect(out).to eq(Bundler::VERSION.to_s)

      bundle_config "simulate_version 5"
      bundle "-v"
      expect(out).to eq("#{Bundler::VERSION} (simulating Bundler 5)")
    end
  end

  context "with --version" do
    it "outputs the version and virtual version if set" do
      bundle "--version"
      expect(out).to eq(Bundler::VERSION.to_s)

      bundle_config "simulate_version 5"
      bundle "--version"
      expect(out).to eq("#{Bundler::VERSION} (simulating Bundler 5)")
    end
  end

  context "with version" do
    context "when released", :ruby_repo do
      before do
        system_gems "bundler-4.9.9", released: true
      end

      it "outputs the version, virtual version if set, and build metadata" do
        bundle "version"
        expect(out).to match(/\A4\.9\.9 \(#{Spec::Builders::BundlerBuilder::RELEASED_BUILT_AT} commit #{COMMIT_HASH}\)\z/)

        bundle_config "simulate_version 5"
        bundle "version"
        expect(out).to match(/\A4\.9\.9 \(simulating Bundler 5\) \(#{Spec::Builders::BundlerBuilder::RELEASED_BUILT_AT} commit #{COMMIT_HASH}\)\z/)
      end
    end

    context "when not released" do
      before do
        system_gems "bundler-4.9.9", released: false
      end

      it "outputs the version, virtual version if set, and build metadata" do
        bundle "version"
        expect(out).to match(/\A4\.9\.9 \(20\d{2}-\d{2}-\d{2} commit #{COMMIT_HASH}\)\z/)

        bundle_config "simulate_version 5"
        bundle "version"
        expect(out).to match(/\A4\.9\.9 \(simulating Bundler 5\) \(20\d{2}-\d{2}-\d{2} commit #{COMMIT_HASH}\)\z/)
      end
    end
  end
end
