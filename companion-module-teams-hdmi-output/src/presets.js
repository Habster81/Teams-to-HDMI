// Button presets: one button per output and Teams input (red = program, green line = signal),
// start/pause per output, pause all / start all, recall per preset
const { combineRgb } = require('@companion-module/base')

const WHITE = combineRgb(255, 255, 255)
const BLACK = combineRgb(0, 0, 0)
const RED = combineRgb(200, 0, 0)
const GREEN = combineRgb(0, 110, 50)
const BLUE = combineRgb(0, 90, 160)

function button(category, name, text, actions, feedbacks = [], bgcolor = BLACK) {
	return {
		type: 'button',
		category,
		name,
		style: { text, size: '14', color: WHITE, bgcolor },
		steps: [{ down: actions, up: [] }],
		feedbacks,
	}
}

function getPresets(self) {
	const presets = {}
	for (const o of self.state.outputs) {
		const category = `Output ${o.id}: ${o.name}`
		for (const i of o.inputs || []) {
			presets[`program_${o.id}_${i.id}`] = button(
				category,
				`Show input ${i.id}`,
				`$(${self.label}:output_${o.id}_input_${i.id}_name)`,
				[{ actionId: 'program', options: { output: o.id, input: i.id } }],
				[
					{
						feedbackId: 'input_signal',
						options: { output: o.id, input: i.id },
						style: { bgcolor: GREEN, color: WHITE },
					},
					{
						feedbackId: 'program_active',
						options: { output: o.id, input: i.id },
						style: { bgcolor: RED, color: WHITE },
					},
				]
			)
		}
		presets[`toggle_${o.id}`] = button(
			category,
			'Start / pause',
			`${o.name}\nSTART/PAUSE`,
			[{ actionId: 'toggle', options: { output: o.id } }],
			[{ feedbackId: 'output_running', options: { output: o.id }, style: { bgcolor: BLUE, color: WHITE } }]
		)
		presets[`cut_${o.id}`] = button(category, 'Cut', `${o.name}\nCUT`, [
			{ actionId: 'transition', options: { output: o.id, type: 'cut', durationMs: 500 } },
		])
		presets[`mix_${o.id}`] = button(
			category,
			'Mix',
			`${o.name}\nMIX`,
			[{ actionId: 'transition', options: { output: o.id, type: 'mix', durationMs: 500 } }],
			[
				{
					feedbackId: 'transition_mix',
					options: { output: o.id },
					style: { bgcolor: combineRgb(180, 120, 0), color: BLACK },
				},
			]
		)
	}
	presets.start_all = button('All outputs', 'Start all', 'START ALL', [{ actionId: 'start_all', options: {} }])
	presets.pause_all = button('All outputs', 'Pause all', 'PAUSE ALL', [{ actionId: 'pause_all', options: {} }], [], RED)
	for (const p of self.presetsList) {
		presets[`preset_${p.id}`] = button('Presets', p.name, p.name, [
			{ actionId: 'preset_recall', options: { preset: p.id } },
		])
	}
	return presets
}

module.exports = { getPresets }
