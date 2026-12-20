# Reviewing user documentation

- [ ] Register new public topics in `docs/localization.json`. Use the English path. Keep Russian and Latvian versions beside it as `.ru.md` and `.lv.md`.
- [ ] Link each language selector to the same topic. Follow links in all three versions and verify heading fragments in the rendered Markdown.
- [ ] Update affected examples, arguments, defaults, warnings and recovery steps in all languages. Explain a single-language correction in the PR or MR.
- [ ] Have a fluent reader check each translation and reproduce the documented result with test data.
- [ ] Run `python3 scripts/check_docs_i18n.py` from the repository root and check packaged links when applicable.
