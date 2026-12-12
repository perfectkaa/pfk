# Examples

Runnable PFK scripts. Each file is a self-contained demo: run it directly
with the interpreter, e.g.

```bash
./pfk examples/data_pipeline.pfk
```

| File | What it demonstrates |
|------|----------------------|
| `web_scraper.pfk` | Fetching fixture HTML, extracting table rows, string/table/math builtins. |
| `json_config_loader.pfk` | Flat-JSON parsing, schema validation, error reporting, string builtins, `os.sleep_ms`. |
| `matrix_ops.pfk` | Matrix multiplication, transpose, formatted numeric output. |
| `coroutine_pipeline.pfk` | Coroutine producer/consumer pipelines (evens, Fibonacci, squares). |
| `cli_todo_app.pfk` | A small in-memory todo list with aggregation builtins. |
| `data_pipeline.pfk` | CSV parsing, aggregation (`table.sum`/`minmax`), sorted copy, per-team counts, `math.lerp`/`clamp`/`dist`/`sign`/`round`. |

The newer builtins (`string.split`, `string.join`, `string.contains`,
`string.count`, `table.find`, `table.sum`, `table.minmax`, `math.lerp`,
`math.dist`, `math.sign`, `math.round`, `os.sleep_ms`) are exercised in
`json_config_loader.pfk` and `data_pipeline.pfk`. See `docs/BUILTINS.md`.
