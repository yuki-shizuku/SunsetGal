<#
Thin wrapper around scripts\sg_build_driver.py — the canonical build entry.
Run the driver directly for more control:
  python scripts\sg_build_driver.py run|sunset-gal|tests [clean]

Usage: .\sg_build.ps1 [target] [clean]
  target = run | sunset-gal | tests (default: run)

Driver hard-codes the project root, so a legacy $args[0] ROOT arg (from
old host-bridge invocations) is dropped automatically.
#>
$driver = Join-Path $PSScriptRoot 'scripts\sg_build_driver.py'
$args_to_pass = $args
if ($args.Count -gt 0) {
    $first = $args[0]
    if ($first -ne 'run' -and $first -ne 'sunset-gal' -and $first -ne 'tests' -and $first -ne '') {
        if ($args.Count -gt 1) {
            $args_to_pass = $args[1..($args.Count - 1)]
        } else {
            $args_to_pass = @()
        }
    }
}
if ($args_to_pass.Count -eq 0) { $args_to_pass = @('run') }
& python $driver @args_to_pass
exit $LASTEXITCODE
