// Actions: switch program, start/pause, transition, audio source, Active Speaker (NDI), presets
function getActions(self) {
	const outputOption = {
		type: 'dropdown',
		id: 'output',
		label: 'HDMI output',
		default: self.outputChoices()[0].id,
		choices: self.outputChoices(),
	}
	const presetChoices = self.presetChoices()
	return {
		program: {
			name: 'Show input (program)',
			options: [
				outputOption,
				{ type: 'number', id: 'input', label: 'Input (Teams inputs, then Active Speaker)', default: 1, min: 1, max: 11 },
			],
			callback: async (action) => {
				await self.command('POST', `/api/outputs/${action.options.output}/program`, {
					input: Number(action.options.input),
				})
			},
		},
		start: {
			name: 'Start output',
			options: [outputOption],
			callback: async (action) => self.command('POST', `/api/outputs/${action.options.output}/start`),
		},
		pause: {
			name: 'Pause output',
			options: [outputOption],
			callback: async (action) => self.command('POST', `/api/outputs/${action.options.output}/pause`),
		},
		toggle: {
			name: 'Start / pause output (toggle)',
			options: [outputOption],
			callback: async (action) => {
				const o = self.output(action.options.output)
				const verb = o && o.running ? 'pause' : 'start'
				await self.command('POST', `/api/outputs/${action.options.output}/${verb}`)
			},
		},
		start_all: {
			name: 'Start all outputs',
			options: [],
			callback: async () => self.command('POST', '/api/start-all'),
		},
		pause_all: {
			name: 'Pause all outputs',
			options: [],
			callback: async () => self.command('POST', '/api/pause-all'),
		},
		transition: {
			name: 'Set transition',
			options: [
				outputOption,
				{
					type: 'dropdown',
					id: 'type',
					label: 'Transition',
					default: 'cut',
					choices: [
						{ id: 'cut', label: 'Cut' },
						{ id: 'mix', label: 'Mix (crossfade)' },
					],
				},
				{ type: 'number', id: 'durationMs', label: 'Mix duration (ms)', default: 500, min: 100, max: 5000 },
			],
			callback: async (action) => {
				await self.command('POST', `/api/outputs/${action.options.output}/transition`, {
					type: action.options.type,
					durationMs: Number(action.options.durationMs),
				})
			},
		},
		audio_source: {
			name: 'Set audio source',
			options: [
				outputOption,
				{
					type: 'number',
					id: 'input',
					label: 'Input (0 = automatic: first input with sound)',
					default: 0,
					min: 0,
					max: 11,
				},
			],
			callback: async (action) => {
				const input = Number(action.options.input)
				await self.command('POST', `/api/outputs/${action.options.output}/audio`, {
					source: input > 0 ? input : 'auto',
				})
			},
		},
		program_active_speaker: {
			name: 'Program: Active Speaker (NDI)',
			options: [outputOption],
			callback: async (action) => self.command('POST', `/api/outputs/${action.options.output}/program/activespeaker`),
		},
		active_speaker_setup: {
			name: 'Active Speaker (NDI) input: on / off, source, delay',
			options: [
				outputOption,
				{
					type: 'dropdown',
					id: 'enabled',
					label: 'Input',
					default: 'on',
					choices: [
						{ id: 'on', label: 'Add (on)' },
						{ id: 'off', label: 'Remove (off)' },
						{ id: 'keep', label: 'Unchanged' },
					],
				},
				{ type: 'textinput', id: 'source', label: 'NDI source (empty = automatic: Active Speaker of the tool computer)', default: '' },
				{ type: 'number', id: 'delayMs', label: 'Picture delay (ms, -1 = unchanged)', default: -1, min: -1, max: 500 },
			],
			callback: async (action) => {
				const body = { source: action.options.source || '' }
				if (action.options.enabled !== 'keep') body.enabled = action.options.enabled === 'on'
				if (Number(action.options.delayMs) >= 0) body.delayMs = Number(action.options.delayMs)
				await self.command('POST', `/api/outputs/${action.options.output}/activespeaker`, body)
			},
		},
		preset_recall: {
			name: 'Recall preset',
			options: [
				{
					type: 'dropdown',
					id: 'preset',
					label: 'Preset',
					default: presetChoices.length ? presetChoices[0].id : 1,
					choices: presetChoices.length ? presetChoices : [{ id: 1, label: '(no presets yet)' }],
				},
			],
			callback: async (action) => self.command('POST', `/api/presets/${action.options.preset}/recall`),
		},
		preset_save: {
			name: 'Save current routing as preset',
			options: [{ type: 'textinput', id: 'name', label: 'Name (same name = overwrite)', default: 'Preset' }],
			callback: async (action) => self.command('POST', '/api/presets', { name: action.options.name }),
		},
	}
}

module.exports = { getActions }
