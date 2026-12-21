# MobileGL

Follow [CONTRIBUTING.md](CONTRIBUTING.md) for architecture, text, formatting and commits. Deliver the change with relevant tests and keep raw working notes outside the repository.

For authorized commits, stage only intended paths. Run `python3 scripts/check_text_hygiene.py scope` and summarize the areas if there are more than three scopes. Write the message to a UTF-8 file without BOM outside the repository. Check it with `python3 scripts/check_text_hygiene.py message <file>` before `git commit -F <file>`. Use `python` on Windows.
