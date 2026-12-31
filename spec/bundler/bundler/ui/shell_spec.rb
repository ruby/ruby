# frozen_string_literal: true

Bundler::TestCase.describe Bundler::UI::Shell do
  subject { described_class.new }

  before { subject.level = "debug" }

  describe "#info" do
    before { subject.level = "info" }
    it "prints to stdout" do
      expect { subject.info("info") }.to output("info\n").to_stdout
    end

    context "when output_stream is :stderr" do
      before { subject.output_stream = :stderr }
      it "prints to stderr" do
        expect { subject.info("info") }.to output("info\n").to_stderr
      end
    end
  end

  describe "wrapping" do
    it "wraps a long message even when it is the first thing printed" do
      ruby <<~R, env: { "THOR_COLUMNS" => "40" }
        require "bundler"
        Bundler::UI::Shell.new.info("word " * 20, wrap: true)
      R

      expect(out).to eq(("word " * 8).strip + "\n" + ("word " * 8).strip + "\n" + ("word " * 4).strip)
    end

    it "wraps a long message when only the shell is required" do
      ruby <<~R, env: { "THOR_COLUMNS" => "40" }
        require "bundler/ui/shell"
        Bundler::UI::Shell.new.info("word " * 20, wrap: true)
      R

      expect(out).to eq(("word " * 8).strip + "\n" + ("word " * 8).strip + "\n" + ("word " * 4).strip)
    end

    it "wraps a long message printed through a replaced shell" do
      ruby <<~R, env: { "THOR_COLUMNS" => "40" }
        require "bundler"
        ui = Bundler::UI::Shell.new
        shell = Object.new
        def shell.say(message, *)
          puts message
        end
        ui.shell = shell
        ui.info("word " * 20, wrap: true)
      R

      expect(out).to eq(("word " * 8).strip + "\n" + ("word " * 8).strip + "\n" + ("word " * 4).strip)
    end
  end

  describe "#confirm" do
    before { subject.level = "confirm" }
    it "prints to stdout" do
      expect { subject.confirm("confirm") }.to output("confirm\n").to_stdout
    end

    context "when output_stream is :stderr" do
      before { subject.output_stream = :stderr }
      it "prints to stderr" do
        expect { subject.confirm("confirm") }.to output("confirm\n").to_stderr
      end
    end
  end

  describe "#warn" do
    before { subject.level = "warn" }
    it "prints to stderr, implicitly adding a newline" do
      expect { subject.warn("warning") }.to output("warning\n").to_stderr
    end
    it "can be told not to emit a newline" do
      expect { subject.warn("warning", false) }.to output("warning").to_stderr
    end
  end

  describe "#debug" do
    it "prints to stdout" do
      expect { subject.debug("debug") }.to output("debug\n").to_stdout
    end

    context "when output_stream is :stderr" do
      before { subject.output_stream = :stderr }
      it "prints to stderr" do
        expect { subject.debug("debug") }.to output("debug\n").to_stderr
      end
    end

    it "prints from a signal handler even when it is the first thing printed" do
      ruby <<~R, env: { "DEBUG" => "1" }
        require "bundler"
        ui = Bundler::UI::Shell.new
        Signal.trap("INT") { ui.debug("interrupted") }
        Process.kill("INT", Process.pid)
      R

      expect(out).to eq("interrupted")
    end
  end

  describe "#error" do
    before { subject.level = "error" }

    it "prints to stderr" do
      expect { subject.error("error!!!") }.to output("error!!!\n").to_stderr
    end

    context "when stderr is closed" do
      it "doesn't report anything" do
        output = begin
                   result = StringIO.new
                   result.close

                   $stderr = result

                   subject.error("Something went wrong")

                   result.string
                 ensure
                   $stderr = STDERR
                 end
        expect(output).to_not eq("Something went wrong")
      end
    end
  end

  describe "threads" do
    it "is thread safe when using with_level" do
      stop_thr1 = false
      stop_thr2 = false

      expect(subject.level).to eq("debug")

      thr1 = Thread.new do
        subject.silence do
          sleep(0.1) until stop_thr1
        end

        stop_thr2 = true
      end

      thr2 = Thread.new do
        subject.silence do
          stop_thr1 = true
          sleep(0.1) until stop_thr2
        end
      end

      [thr1, thr2].each(&:join)

      expect(subject.level).to eq("debug")
    end
  end
end
