# frozen_string_literal: true

require "bundler"
require "bundler/friendly_errors"
require "cgi/escape"
require "cgi/util" unless defined?(CGI::EscapeExt)

Bundler::TestCase.describe Bundler, "friendly errors" do
  context "with invalid YAML in .gemrc" do
    before do
      File.open(home(".gemrc"), "w") do |f|
        f.write "invalid: yaml: hah"
      end
    end

    after do
      FileUtils.rm(home(".gemrc"))
    end

    it "reports a relevant friendly error message" do
      gemfile <<-G
        source "https://gem.repo1"
        gem "myrack"
      G

      bundle :install, env: { "DEBUG" => "true" }

      expect(err).to include("Failed to load #{home(".gemrc")}")
    end
  end

  it "calls log_error in case of exception" do
    exception = Bundler::GemfileNotFound.new("sample_message")
    ui = record_ui do
      expect do
        Bundler.with_friendly_errors do
          raise exception
        end
      end.to raise_error(SystemExit)
    end
    expect(ui.calls(:error)).to eq([["sample_message", { wrap: true }]])
  end

  it "calls exit_status on exception" do
    exception = Bundler::GemfileNotFound.new
    expect do
      Bundler.with_friendly_errors do
        raise exception
      end
    end.to raise_error(SystemExit) {|e| expect(e.status).to eq(10) }
  end

  describe "#log_error" do
    shared_examples "Bundler.ui receive error" do |error, message|
      it "" do
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:error)).to eq([[message || error.message]])
      end
    end

    shared_examples "Bundler.ui receive trace" do |error|
      it "" do
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:trace)).to eq([[error]])
      end
    end

    context "YamlSyntaxError" do
      it_behaves_like "Bundler.ui receive error", Bundler::YamlSyntaxError.new(StandardError.new, "sample_message")

      it "Bundler.ui receive trace" do
        std_error = StandardError.new
        exception = Bundler::YamlSyntaxError.new(std_error, "sample_message")
        ui = record_ui { Bundler::FriendlyErrors.log_error(exception) }
        expect(ui.calls(:trace)).to eq([[std_error]])
      end
    end

    context "Dsl::DSLError, GemspecError" do
      it_behaves_like "Bundler.ui receive error", Bundler::Dsl::DSLError.new("description", "dsl_path", "backtrace")
      it_behaves_like "Bundler.ui receive error", Bundler::GemspecError.new
    end

    context "GemRequireError" do
      let(:orig_error) { StandardError.new.tap {|e| e.set_backtrace([]) } }
      let(:error) { Bundler::GemRequireError.new(orig_error, "sample_message") }

      it "Bundler.ui receive error" do
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:error)).to eq([[error.message]])
      end

      it "writes to Bundler.ui.trace" do
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:trace)).to eq([[orig_error]])
      end
    end

    context "BundlerError" do
      it "Bundler.ui receive error" do
        error = Bundler::BundlerError.new
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:error)).to eq([[error.message, { wrap: true }]])
      end
    end

    context "Thor::Error" do
      it_behaves_like "Bundler.ui receive error", Bundler::Thor::Error.new
    end

    context "Interrupt" do
      it "Bundler.ui receive error" do
        ui = record_ui { Bundler::FriendlyErrors.log_error(Interrupt.new) }
        expect(ui.calls(:error)).to eq([["\nQuitting..."]])
      end
      it_behaves_like "Bundler.ui receive trace", Interrupt.new
    end

    context "Gem::InvalidSpecificationException" do
      it "Bundler.ui receive error" do
        error = Gem::InvalidSpecificationException.new
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:error)).to eq([[error.message, { wrap: true }]])
      end
    end

    context "SystemExit" do
      # Does nothing
    end

    context "Java::JavaLang::OutOfMemoryError", :jruby_only do
      it "Bundler.ui receive error" do
        error = Java::JavaLang::OutOfMemoryError.new
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.calls(:error).map(&:size)).to eq([1])
        expect(ui.calls(:error)[0][0]).to match(/JVM has run out of memory/)
      end
    end

    context "unexpected error" do
      it "calls request_issue_report_for with error" do
        error = StandardError.new("sample_message")
        ui = record_ui { Bundler::FriendlyErrors.log_error(error) }
        expect(ui.messages(:error).first).to match(/\A--- ERROR REPORT TEMPLATE -.*^StandardError: sample_message$/m)
      end
    end
  end

  describe "#exit_status" do
    it "calls status_code for BundlerError" do
      error = Bundler::GemfileNotFound.new
      expect(Bundler::FriendlyErrors.exit_status(error)).to eq(10)
    end

    it "returns 15 for Thor::Error" do
      error = Bundler::Thor::Error.new
      expect(Bundler::FriendlyErrors.exit_status(error)).to eq(15)
    end

    it "calls status for SystemExit" do
      error = SystemExit.new(3)
      expect(Bundler::FriendlyErrors.exit_status(error)).to eq(3)
    end

    it "returns 1 in other cases" do
      error = StandardError.new
      expect(Bundler::FriendlyErrors.exit_status(error)).to eq(1)
    end
  end

  describe "#request_issue_report_for" do
    it "calls relevant methods for Bundler.ui" do
      ui = record_ui { Bundler::FriendlyErrors.request_issue_report_for(StandardError.new) }
      expect(ui.calls(:info)).to be_empty
      expect(ui.calls(:error).size).to eq(3)
      expect(ui.calls(:warn)).to be_empty
    end

    it "includes error class, message and backlog" do
      error = StandardError.new("sample_message")
      error.set_backtrace(["foo.rb:1", "bar.rb:2"])

      ui = record_ui { Bundler::FriendlyErrors.request_issue_report_for(error) }
      expect(ui.messages(:error).first).to include("StandardError: sample_message\n  foo.rb:1\n          bar.rb:2\n")
    end
  end

  describe "#issues_url" do
    it "generates a search URL for the exception message" do
      exception = Exception.new("Exception message")

      expect(Bundler::FriendlyErrors.issues_url(exception)).to eq("https://github.com/ruby/rubygems/search?q=Exception+message&type=Issues")
    end

    it "generates a search URL for only the first line of a multi-line exception message" do
      exception = Exception.new(<<END)
First line of the exception message
Second line of the exception message
END

      expect(Bundler::FriendlyErrors.issues_url(exception)).to eq("https://github.com/ruby/rubygems/search?q=First+line+of+the+exception+message&type=Issues")
    end

    it "generates the url without colons" do
      exception = Exception.new(<<END)
Exception ::: with ::: colons :::
END
      issues_url = Bundler::FriendlyErrors.issues_url(exception)
      expect(issues_url).not_to include("%3A")
      expect(issues_url).to eq("https://github.com/ruby/rubygems/search?q=#{CGI.escape("Exception     with     colons    ")}&type=Issues")
    end

    it "removes information after - for Errono::EACCES" do
      exception = Exception.new(<<END)
Errno::EACCES: Permission denied @ dir_s_mkdir - /Users/foo/bar/
END
      exception.extend(Errno)
      issues_url = Bundler::FriendlyErrors.issues_url(exception)
      expect(issues_url).not_to include("/Users/foo/bar")
      expect(issues_url).to eq("https://github.com/ruby/rubygems/search?q=#{CGI.escape("Errno  EACCES  Permission denied @ dir_s_mkdir ")}&type=Issues")
    end
  end
end
