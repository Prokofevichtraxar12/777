Import("env")

# Select the checked-in bundle in this environment only. Creating WebContent.h
# under include/ changed PlatformIO's project checksum after the first build,
# cleaning *all* environments on the next run. It also raced other targets.
target_name = env['PIOENV'].upper()
role = 'tx' if '_TX_' in target_name else 'rx'
suffix = '-8285' if 'ESP8285' in target_name else ''
chips = [name.lower() for name in ('SX128X', 'SX127X', 'LR1121')
         if f'-DRADIO_{name}=1' in env['BUILD_FLAGS']]
if len(chips) != 1:
    raise ValueError("Expected one radio type for the web bundle")
header = f'web-{chips[0]}-{role}{suffix}.h'
env.Append(CPPPATH=['$PROJECT_DIR/html/headers'],
           CPPDEFINES=[('ELRS_WEB_HEADER', env.StringifyMacro(header))])
