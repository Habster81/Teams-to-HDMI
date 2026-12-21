// Feedbacks: program input (red tally), Teams signal present, Active Speaker on program, output running
const { combineRgb } = require('@companion-module/base')

function getFeedbacks(self) {
	const outputOption = {
		type: 'dropdown',
		id: 'output',
		label: 'HDMI output',
		default: self.outputChoices()[0].id,
		choices: self.outputChoices(),
	}
	const inputOption = { type: 'number', id: 'input', label: 'Input (Teams, then Active Speaker)', default: 1, min: 1, max: 11 }
	const input = (fb) => {
		const o = self.output(fb.options.output)
		return o && (o.inputs || []).find((i) => i.id === Number(fb.options.input))
	}
	return {
		program_active: {
			type: 'boolean',
			name: 'Teams input is on program',
			description: 'The HDMI output shows this Teams input',
			defaultStyle: { bgcolor: combineRgb(200, 0, 0), color: combineRgb(255, 255, 255) },
			options: [outputOption, inputOption],
			callback: (fb) => {
				const o = self.output(fb.options.output)
				return !!o && o.program === Number(fb.options.input)
			},
		},
		input_signal: {
			type: 'boolean',
			name: 'Teams input has a picture',
			description: 'Teams sends video to this input (the output must be running)',
			defaultStyle: { bgcolor: combineRgb(0, 110, 50), color: combineRgb(255, 255, 255) },
			options: [outputOption, inputOption],
			callback: (fb) => {
				const i = input(fb)
				return !!i && !!i.signal
			},
		},
		active_speaker_program: {
			type: 'boolean',
			name: 'Active Speaker (NDI) is on program',
			description: 'The HDMI output shows its Active Speaker (NDI) input',
			defaultStyle: { bgcolor: combineRgb(200, 0, 0), color: combineRgb(255, 255, 255) },
			options: [outputOption],
			callback: (fb) => {
				const o = self.output(fb.options.output)
				const a = o && (o.inputs || []).find((i) => i.type === 'ndi')
				return !!a && o.program === a.id
			},
		},
		output_running: {
			type: 'boolean',
			name: 'Output is running',
			description: 'The output is started (not paused)',
			defaultStyle: { bgcolor: combineRgb(0, 90, 160), color: combineRgb(255, 255, 255) },
			options: [outputOption],
			callback: (fb) => {
				const o = self.output(fb.options.output)
				return !!o && !!o.running
			},
		},
		transition_mix: {
			type: 'boolean',
			name: 'Transition is Mix',
			description: 'The output crossfades instead of cutting',
			defaultStyle: { bgcolor: combineRgb(180, 120, 0), color: combineRgb(0, 0, 0) },
			options: [outputOption],
			callback: (fb) => {
				const o = self.output(fb.options.output)
				return !!o && !!o.transition && o.transition.type === 'mix'
			},
		},
	}
}

module.exports = { getFeedbacks }
