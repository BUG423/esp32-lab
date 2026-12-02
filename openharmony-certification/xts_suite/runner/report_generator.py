"""Reports describe exactly the executed local models, never certification."""
import html
import json
from pathlib import Path


class CtrReportGenerator:
    def __init__(self, run_data):
        self.data = run_data

    def generate_json(self, output):
        Path(output).write_text(json.dumps(self.data, ensure_ascii=False, indent=2) + "\n")

    def generate_markdown(self, output):
        summary = self.data["summary"]
        rows = ["# Local compatibility model test report", "",
            "Scope: **host-model**. Target hardware: **not verified**. Official ACTS/certification: **not assessed**.", "",
            f"Run: {self.data['timestamp']}", "", f"Result: **{summary['verdict']}**", "",
            f"Cases: {summary['passed_tests']}/{summary['total_tests']} passed; assertions: {summary['assertions_passed']}/{summary['assertions_total']}.", "",
            "Selected modules: " + ", ".join(self.data["selected_modules"]), "",
            "Status counts: " + json.dumps(summary["status_counts"]), "",
            "| Case | Status | Error |", "| --- | --- | --- |"]
        for record in self.data["test_cases"]:
            error = record["error_message"].replace("|", "\\|").replace("\n", " ")
            rows.append(f"| {record['class']}.{record['name']} | {record['status']} | {error} |")
        rows.extend(["", *summary.get("discovery_errors", [])])
        Path(output).write_text("\n".join(rows) + "\n")

    def generate_html(self, output):
        summary = self.data["summary"]
        body = html.escape(json.dumps(self.data, ensure_ascii=False, indent=2))
        Path(output).write_text('<!doctype html><meta charset="utf-8"><title>Local model test report</title>'
            '<h1>Local compatibility model test report</h1>'
            '<p>Host models only. Target hardware not verified. Official certification not assessed.</p>'
            f'<h2>{html.escape(summary["verdict"])}</h2><pre>{body}</pre>')
